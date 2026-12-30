#include "task-manager.h"
#include "runtime-api/runtime-internal.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"
#include "sync-limits.h"
#include "system-manager/system-manager.h"
#include <chrono>
#include <cstdlib>
#include <cstring>

#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
#elif defined(__i386__) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace rapidlink
{
    namespace
    {
#ifndef __EMSCRIPTEN__
        /** 轻量自旋提示，避免同步等待持续占满执行单元 */
        inline void spinPause()
        {
#if defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__)
            _mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
            __asm__ volatile("yield" ::: "memory");
#else
            std::this_thread::yield();
#endif
        }
#endif
    }

    /** 先在锁内推进通知序号再唤醒，等待方可识别进入休眠前已发生的通知。 */
    void FTaskManager::notifySyncWaiters()
    {
        {
            std::lock_guard<std::mutex> lock(this->m_syncWakeMutex);
            this->m_syncWakeEpoch.fetch_add(1ULL, std::memory_order_release);
        }
        this->m_syncWakeCv.notify_all();
    }

    /** 同步回复由调用方持有，复制信封和载荷后即可释放接收帧。 */
    void FTaskCallStack::FLevel::complete(const envelope_t &frame)
    {
        done = true;
        if (!outReply)
        {
            ok = true;
            return;
        }
        const size_t payloadLen = frame.payload ? frame.payloadLen : 0U;
        if (payloadLen > SIZE_MAX - sizeof(runtime_envelope_t))
        {
            return;
        }
        auto *reply = static_cast<runtime_envelope_t *>(std::malloc(sizeof(runtime_envelope_t) + payloadLen));
        if (!reply)
        {
            return;
        }
        *reply = runtime_message_view(frame);
        auto *payload = reinterpret_cast<uint8_t *>(reply + 1);
        if (payloadLen)
        {
            std::memcpy(payload, frame.payload, payloadLen);
        }
        reply->payload = payloadLen ? payload : nullptr;
        reply->payloadLen = static_cast<uint32_t>(payloadLen);
        *outReply = reply;
        ok = true;
    }

    /** 同步阻塞等待直到完成（前 500us 零系统调用自旋，长耗时切换为条件变量 + 共享内存门控按需唤醒） */
    bool FTaskManager::sync(FSyncContext &ctx)
    {
        auto spinDeadline = std::chrono::steady_clock::now() + std::chrono::microseconds(500);

        while (!ctx.done && !this->m_stopping)
        {
            const uint64_t wakeEpochBefore = this->m_syncWakeEpoch.load(std::memory_order_acquire);

            const bool hadDispatchWork = pApplication->systemManager()->threadDispatchService()->process();
            if (ctx.done || this->m_stopping)
            {
                break;
            }
            const bool hadQueuedWork = this->m_bRecvEnvelopeWrap.load(std::memory_order_acquire) ||
                                       this->m_bOpenScript.load(std::memory_order_acquire) ||
                                       this->m_bClosedScript.load(std::memory_order_acquire);
            if (hadQueuedWork)
            {
                this->implement();
            }
            if (ctx.done || this->m_stopping)
            {
                break;
            }
            FConnectManager *connections = pApplication->connectManager();
            const bool hadFastActivity = connections->poll();
            if (ctx.done || this->m_stopping)
            {
                break;
            }

            if (hadDispatchWork || hadQueuedWork || hadFastActivity)
            {
                spinDeadline = std::chrono::steady_clock::now() + std::chrono::microseconds(500);
                continue;
            }

#ifdef __EMSCRIPTEN__
            if (!connections->waitForRequest())
            {
                break;
            }
#else
            if (std::chrono::steady_clock::now() < spinDeadline)
            {
                spinPause();
                continue;
            }

            /** 外层 poll 回调此时也在栈上等待，不能依赖它恢复唤醒。
             *  先挂载再复查槽位，epoch 覆盖从本轮轮询到进入条件变量之间的通知。 */
            if (!connections->setSyncSleeping(true))
            {
                std::unique_lock<std::mutex> lock(this->m_syncWakeMutex);
                this->m_syncWakeCv.wait_for(lock, std::chrono::milliseconds(2), [&]()
                                            { return ctx.done || this->m_stopping ||
                                                     this->m_syncWakeEpoch.load(std::memory_order_acquire) != wakeEpochBefore; });
            }
            // 恢复主动轮询后才允许业务重入，子层独立管理自己的休眠。
            connections->setSyncSleeping(false);
#endif
        }

        return ctx.ok;
    }

    /** 子层退出时恢复父层的入站顺序，只有最外层退出才切回正常调度。 */
    void FTaskManager::leaveSync()
    {
        this->m_syncCalls.pop();
        if (this->m_syncCalls.active())
        {
            if (!this->m_stopping && !this->m_syncCalls.done())
            {
                this->resumeInbound();
            }
            return;
        }
        this->m_inSyncWait.store(false, std::memory_order_release);
        if (this->m_stopping)
        {
            return;
        }
        pApplication->connectManager()->endSyncWait();
#ifndef __EMSCRIPTEN__
        /** WASM 的 post 会内联执行，延期帧交给外部循环下一轮 runtime_poll。 */
        if (!this->m_asyncWork.empty() || this->m_hasDeferred || this->m_bRecvEnvelopeWrap.load(std::memory_order_acquire) ||
            this->m_bOpenScript.load(std::memory_order_acquire) ||
            this->m_bClosedScript.load(std::memory_order_acquire))
        {
            this->notifyMainThreadWork();
        }
#endif
    }

    /** 同步发送一帧信封并在主线程等待回复（仅主线程调用） */
    bool FTaskManager::sendSync(uint32_t clientId, const envelope_t &envelope, runtime_envelope_t **outReply)
    {
        // 在带出前序帧、轮询和登记等待之前拒绝超深调用。
        if (this->m_stopping || this->m_syncCalls.depth() >= kMaxSyncDepth)
        {
            return false;
        }

#ifdef __EMSCRIPTEN__
        if (!pApplication->connectManager()->supportsSyncWait())
        {
            return false;
        }
#endif

        const auto client = this->m_clients.find(clientId);
        if (client == this->m_clients.end() || client->second.closing || !(envelope.ctrl & ENVELOPE_CTRL_EXPECT_REPLY))
        {
            return false;
        }

        const uint32_t version = client->second.envelopeProtoVersion;
        envelope_t request = envelope;
        request.causalityId = m_dispatchCausalityId ? m_dispatchCausalityId : nextCausalityId();
        // 等待泵本身不继承调用者的上下文，反调由 dispatchBusiness 重新建立。
        FCausalityScope suspended(m_dispatchCausalityId, 0ULL);
        if (client->second.syncFlag)
        {
            request.ctrl |= ENVELOPE_CTRL_SYNC;
        }
        this->sendPrecedingFrames(clientId, envelope);
        /** 先收集快通道旧帧，避免将已到达的独立请求误认为本层的反向调用。 */
        this->m_collecting = true;
        pApplication->connectManager()->poll();
        this->m_collecting = false;
        if (this->m_stopping)
        {
            return false;
        }

        FSyncContext ctx;
        ctx.outReply = outReply;
        // 发送失败也必须弹出本层并恢复父层，避免同步状态残留到下一次调用。
        this->m_syncCalls.push(ctx, clientId, request, ++this->m_callGeneration);
        struct FSyncGuard
        {
            FTaskManager *self;
            ~FSyncGuard() { self->leaveSync(); }
        } guard{this};

        if (!ctx.parent)
        {
            this->m_inSyncWait.store(true, std::memory_order_release);
            pApplication->connectManager()->beginSyncWait();
        }
        return this->send(clientId, version, request) && this->sync(ctx);
    }
} // namespace rapidlink
