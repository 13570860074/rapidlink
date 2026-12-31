#include "task-manager.h"
#include "dispatch/runtime-internal.h"
#include "task-platform.h"
#include "sync-limits.h"
#include <cstdlib>
#include <cstring>

namespace rapidlink
{
    /** 先在锁内推进通知序号再唤醒，等待方可识别进入休眠前已发生的通知。 */
    void FTaskManager::notifySyncWaiters()
    {
        {
            std::lock_guard<std::mutex> lock(this->m_syncWakeMutex);
            this->m_syncWakeEpoch.fetch_add(1ULL, std::memory_order_release);
        }
        this->m_syncWakeCv.notify_all();
    }

    /** 接收帧只在本次派发内有效。优先写入调用方的缓冲区，空间不足时一次分配完整回复。 */
    void FTaskCallStack::FLevel::complete(const envelope_t &frame)
    {
        done = true;
        if (!output)
        {
            ok = true;
            return;
        }
        const size_t payloadLen = frame.payload ? frame.payloadLen : 0U;
        uint8_t *destination = output->data;
        runtime_envelope_t *owned = nullptr;
        if (!destination || payloadLen > output->capacity)
        {
            // 独立回复的消息头和载荷共用一次分配。空载荷仍需保留可单独释放的消息头。
            if (payloadLen > SIZE_MAX - sizeof(runtime_envelope_t))
            {
                return;
            }
            owned = static_cast<runtime_envelope_t *>(std::malloc(sizeof(runtime_envelope_t) + payloadLen));
            if (!owned)
            {
                return;
            }
            destination = reinterpret_cast<uint8_t *>(owned + 1);
        }

        if (payloadLen)
        {
            std::memcpy(destination, frame.payload, payloadLen);
        }
        output->reply = runtime_message_view(frame);
        output->reply.payload = payloadLen ? destination : nullptr;
        output->reply.payloadLen = static_cast<uint32_t>(payloadLen);
        output->overflow = owned;
        if (owned)
        {
            *owned = output->reply;
        }
        ok = true;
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
        task_platform::endWait();
#ifndef __EMSCRIPTEN__
        /** WASM 的 post 会内联执行，延期帧交给外部循环下一轮 runtime_poll。 */
        if (!this->m_asyncWork.empty() || this->m_hasDeferred || this->hasPendingInbound())
        {
            this->notifyMainThreadWork();
        }
#endif
    }

    bool FTaskManager::sendSync(uint32_t clientId, const envelope_t &envelope, runtime_envelope_t **outReply)
    {
        runtime_reply_buffer_t output = {};
        const bool ok = sendSync(clientId, envelope, outReply ? &output : nullptr);
        if (outReply)
        {
            *outReply = output.overflow;
        }
        return ok;
    }

    /** 同步发送一帧信封并在主线程等待回复（仅主线程调用） */
    bool FTaskManager::sendSync(uint32_t clientId, const envelope_t &envelope, runtime_reply_buffer_t *output)
    {
        // 在带出前序帧、轮询和登记等待之前拒绝超深调用。
        if (this->m_stopping || this->m_syncCalls.depth() >= kMaxSyncDepth)
        {
            return false;
        }

        if (!task_platform::supportsWait())
        {
            return false;
        }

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
        try
        {
            task_platform::collect();
        }
        catch (...)
        {
            // 采集尚未进入同步栈。失败时不能让后续正常消息继续滞留。
            this->m_collecting = false;
            return false;
        }
        this->m_collecting = false;
        if (this->m_stopping)
        {
            return false;
        }

        FSyncContext ctx;
        ctx.output = output;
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
            task_platform::beginWait();
        }
        return this->send(clientId, version, request) && this->sync(ctx);
    }
} // namespace rapidlink
