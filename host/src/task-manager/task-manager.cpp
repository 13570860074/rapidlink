#include "task-manager.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"
#include "event-manager/event-manager.h"
#include "runtime-api/runtime-internal.h"
#include "script-manager/script-manager.h"
#include "system-manager/system-manager.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <new>

#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
#elif defined(__i386__) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace runtime
{

    namespace
    {
        /** JS number 53 位安全整数上限 */
        constexpr uint64_t kMaxSafeId = (UINT64_C(1) << 53) - 1ULL;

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

    FTaskManager::FTaskManager()
        : m_streamService(new FTaskStreamService(this)),
          m_eventService(new FTaskEventService(this)),
          m_taskId(2ULL),
          m_nextWaitToken(1ULL),
          m_envelopeVersion(0U),
          m_bClosedScript(false),
          m_bOpenScript(false),
          m_bRecvEnvelopeWrap(false),
          m_waitSyncCount(0U)
    {
    }

    FTaskManager::~FTaskManager()
    {
        if (this->m_alive)
        {
            *this->m_alive = false;
        }
        this->notifySyncWaiters();

        /** 消费所有未完成的等待任务 */
        this->m_waitTasks.clear();

        std::deque<FEnvelopeWrap *> leftover;
        {
            std::lock_guard<std::mutex> lock(this->m_recvEnvelopeMutex);
            leftover.swap(this->m_recvEnvelopeWraps);
            this->m_bRecvEnvelopeWrap.store(false, std::memory_order_release);
        }
        for (FEnvelopeWrap *wrap : leftover)
        {
            this->m_wrapPool.release(wrap);
        }

        delete this->m_streamService;
        delete this->m_eventService;
    }

    void FTaskManager::notifySyncWaiters()
    {
        {
            std::lock_guard<std::mutex> lock(this->m_syncWakeMutex);
            this->m_syncWakeEpoch.fetch_add(1ULL, std::memory_order_release);
        }
        this->m_syncWakeCv.notify_all();
    }

    void FTaskManager::notifyMainThreadWork()
    {
        if (this->m_waitSyncCount.load(std::memory_order_acquire) > 0U)
        {
            this->notifySyncWaiters();
            return;
        }
        pApplication->systemManager()->threadDispatchService()->post(&FTaskManager::onPlatformTaskDispatch, this);
    }

    void FTaskManager::handleClientOpened(uint32_t clientId, uint32_t clientEnvelopeVersion)
    {
        {
            std::lock_guard<std::mutex> lock(this->m_globalMutex);
            FOpenScript item;
            item.clientId = clientId;
            item.envelopeVersion = clientEnvelopeVersion;
            this->m_openScripts.push_back(item);
            this->m_bOpenScript.store(true, std::memory_order_release);
        }
        this->notifyMainThreadWork();
    }

    void FTaskManager::handleClientClosed(uint32_t clientId)
    {
        this->discardQueuedFrames(clientId);
        {
            std::lock_guard<std::mutex> lock(this->m_globalMutex);
            this->m_closedScripts.push_back(clientId);
            this->m_bClosedScript.store(true, std::memory_order_release);
        }
        this->notifyMainThreadWork();
    }

    void FTaskManager::onPlatformTaskDispatch(void *pointer)
    {
        static_cast<FTaskManager *>(pointer)->implement();
    }

    void FTaskManager::onConnectOpenEvent(void *userData, uint32_t clientId, uint32_t envelopeVersion)
    {
        static_cast<FTaskManager *>(userData)->handleClientOpened(clientId, envelopeVersion);
    }

    void FTaskManager::onConnectCloseEvent(void *userData, uint32_t clientId)
    {
        static_cast<FTaskManager *>(userData)->handleClientClosed(clientId);
    }

    void FTaskManager::onConnectRecvMsgEvent(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len)
    {
        static_cast<FTaskManager *>(userData)->handleRecvMessage(clientId, data, len);
    }

    /** 初始化 */
    void FTaskManager::onInit()
    {
        this->m_initThreadId = std::this_thread::get_id();
        this->m_envelopeVersion = runtime_envelope_version();

        pApplication->eventManager()->on(EEventType::kConnect_Open, reinterpret_cast<void *>(&FTaskManager::onConnectOpenEvent), this);
        pApplication->eventManager()->on(EEventType::kConnect_Close, reinterpret_cast<void *>(&FTaskManager::onConnectCloseEvent), this);
        pApplication->eventManager()->on(EEventType::kConnect_RecvMsg, reinterpret_cast<void *>(&FTaskManager::onConnectRecvMsgEvent), this);
    }

    /** 流服务 */
    FTaskStreamService *FTaskManager::streamService()
    {
        return this->m_streamService;
    }

    /** 事件服务 */
    FTaskEventService *FTaskManager::eventService()
    {
        return this->m_eventService;
    }

    bool FTaskManager::isMainThread() const
    {
        return std::this_thread::get_id() == this->m_initThreadId;
    }

    uint64_t FTaskManager::nextId()
    {
        uint64_t id = this->m_taskId;
        if (id == 0ULL || id > kMaxSafeId)
        {
            id = 2ULL;
        }
        this->m_taskId = id + 2ULL;
        return id;
    }

    void FTaskManager::discardQueuedFrames(uint32_t clientId, uint64_t taskId, uint64_t seq)
    {
        std::lock_guard<std::mutex> lock(this->m_recvEnvelopeMutex);
        auto &queue = this->m_recvEnvelopeWraps;
        auto end = std::remove_if(queue.begin(), queue.end(), [&](FEnvelopeWrap *wrap)
                                  {
        const envelope_t &frame = wrap->envelope;
        if (wrap->clientId != clientId)
        {
            return false;
        }
        if (taskId != 0ULL && (frame.type != ENVELOPE_MESSAGE_RESPONSE ||
                               frame.id != taskId || (seq != 0ULL && frame.seq != seq)))
        {
            return false;
        }
        this->m_wrapPool.release(wrap);
        return true; });
        queue.erase(end, queue.end());
        this->m_bRecvEnvelopeWrap.store(!queue.empty(), std::memory_order_release);
    }

    void FTaskManager::handleRecvMessage(uint32_t clientId, const uint8_t *data, uint32_t len)
    {
        envelope_t envelope = {};
        if (envelope_decode(data, len, &envelope) != ENVELOPE_TRUE)
        {
            return;
        }

        /** 尚未派发的回复不再优先于取消，回调只在主线程执行 */
        if (envelope.type == ENVELOPE_MESSAGE_CANCEL && this->m_bRecvEnvelopeWrap.load(std::memory_order_acquire))
        {
            this->discardQueuedFrames(clientId, envelope.id, envelope.seq);
        }

        if (this->isMainThread())
        {
            if (this->m_bRecvEnvelopeWrap.load(std::memory_order_acquire) ||
                this->m_bClosedScript.load(std::memory_order_acquire))
            {
                const std::shared_ptr<bool> alive = this->m_alive;
                this->implement();
                if (!*alive)
                {
                    return;
                }
            }
            this->implement(clientId, &envelope);
            return;
        }

        FEnvelopeWrap *wrap = this->m_wrapPool.acquire();
        wrap->clientId = clientId;
        wrap->envelope = envelope;
        if (envelope.payload != NULL && envelope.payloadLen > 0U)
        {
            wrap->payload.assign(envelope.payload, envelope.payload + envelope.payloadLen);
            wrap->envelope.payload = wrap->payload.data();
        }
        else
        {
            wrap->payload.clear();
            wrap->envelope.payload = NULL;
        }
        {
            std::lock_guard<std::mutex> lock(this->m_recvEnvelopeMutex);
            this->m_recvEnvelopeWraps.push_back(wrap);
            this->m_bRecvEnvelopeWrap.store(true, std::memory_order_release);
        }

        this->notifyMainThreadWork();
    }

    /** 在主线程统一处理接收队列与连接事件（返回本次是否实际消费了事件） */
    bool FTaskManager::implement()
    {
        const std::shared_ptr<bool> alive = this->m_alive;
        bool hadActivity = false;

        if (this->m_bOpenScript.load(std::memory_order_acquire))
        {
            std::vector<FOpenScript> openScripts;
            {
                std::lock_guard<std::mutex> lock(this->m_globalMutex);
                openScripts.swap(this->m_openScripts);
                this->m_bOpenScript.store(false, std::memory_order_release);
            }
            if (!openScripts.empty())
            {
                hadActivity = true;
            }
            for (const FOpenScript &item : openScripts)
            {
                if (!*alive)
                {
                    return hadActivity;
                }
                this->m_scriptEnvelopeVersions[item.clientId] = item.envelopeVersion;
                this->m_cachedVersionClientId = item.clientId;
                this->m_cachedNegotiatedVersion = std::min(this->m_envelopeVersion, item.envelopeVersion);
                runtime_dispatch_open(item.clientId);
            }
        }

        if (!*alive)
        {
            return hadActivity;
        }

        if (this->m_bClosedScript.load(std::memory_order_acquire))
        {
            std::vector<uint32_t> closedScripts;
            {
                std::lock_guard<std::mutex> lock(this->m_globalMutex);
                closedScripts.swap(this->m_closedScripts);
                this->m_bClosedScript.store(false, std::memory_order_release);
            }
            if (!closedScripts.empty())
            {
                hadActivity = true;
            }
            for (uint32_t closedClientId : closedScripts)
            {
                if (!*alive)
                {
                    return hadActivity;
                }
                this->m_scriptEnvelopeVersions.erase(closedClientId);
                if (this->m_cachedVersionClientId == closedClientId)
                {
                    this->m_cachedVersionClientId = 0U;
                    this->m_cachedNegotiatedVersion = 0U;
                }
                this->m_waitTasks.cancel(closedClientId);
                if (!*alive)
                {
                    return hadActivity;
                }
                this->m_eventService->unregisterClient(closedClientId);
                if (!*alive)
                {
                    return hadActivity;
                }
                runtime_dispatch_close(closedClientId);
            }
        }

        if (!*alive)
        {
            return hadActivity;
        }

        if (this->m_bRecvEnvelopeWrap.load(std::memory_order_acquire))
        {
            /** 单帧出队，业务回调期间其余帧仍可被取消或断连移除 */
            std::unique_lock<std::mutex> lock(this->m_recvEnvelopeMutex);
            auto &queue = this->m_recvEnvelopeWraps;
            size_t remaining = queue.size();
            while (remaining > 0U && !queue.empty())
            {
                hadActivity = true;
                FEnvelopeWrap *wrap = queue.front();
                queue.pop_front();
                --remaining;
                if (queue.empty())
                {
                    this->m_bRecvEnvelopeWrap.store(false, std::memory_order_release);
                }
                lock.unlock();

                const uint32_t clientId = wrap->clientId;
                envelope_t envelope = wrap->envelope;
                std::vector<uint8_t> payload;
                payload.swap(wrap->payload);
                envelope.payload = payload.empty() ? NULL : payload.data();
                this->m_wrapPool.release(wrap);
                this->implement(clientId, &envelope);
                if (!*alive || remaining == 0U)
                {
                    return hadActivity;
                }
                lock.lock();
            }
        }
        return hadActivity;
    }

    /** 按消息类型互斥派发单条信封 */
    void FTaskManager::implement(uint32_t clientId, envelope_t *envelope)
    {
        if (envelope->type == ENVELOPE_MESSAGE_REQUEST)
        {
            if (!pApplication->scriptManager()->onRequest(clientId, envelope))
            {
                runtime_dispatch_task(clientId, envelope);
            }
        }
        else if (envelope->type == ENVELOPE_MESSAGE_RESPONSE)
        {
            if (!this->m_waitTasks.reply(clientId, *envelope))
            {
                runtime_dispatch_reply(clientId, envelope);
            }
        }
        else if (envelope->type == ENVELOPE_MESSAGE_STREAM)
        {
            runtime_dispatch_stream(clientId, envelope);
        }
        else if (envelope->type == ENVELOPE_MESSAGE_EVENT)
        {
            this->m_eventService->handleEvent(clientId, envelope);
        }
        else if (envelope->type == ENVELOPE_MESSAGE_CANCEL)
        {
            if (!this->m_waitTasks.cancel(clientId, envelope->id, envelope->seq))
            {
                runtime_dispatch_cancel(clientId, envelope);
            }
        }
    }

    /** 同步等待内部回复回调 */
    void RUNTIME_SDK_CALL FTaskManager::onSyncReply(void *userData, uint32_t, const envelope_t *envelope)
    {
        FSyncContext *ctx = static_cast<FSyncContext *>(userData);
        ctx->done = true;
        if (envelope == NULL || envelope->type != ENVELOPE_MESSAGE_RESPONSE)
        {
            ctx->ok = false;
            return;
        }

        ctx->ok = true;
        if (ctx->outReply != NULL)
        {
            const size_t payloadLen = (envelope->payload != NULL && envelope->payloadLen > 0U)
                                          ? static_cast<size_t>(envelope->payloadLen)
                                          : 0U;
            if (payloadLen > SIZE_MAX - sizeof(envelope_t))
            {
                ctx->ok = false;
                return;
            }
            const size_t totalBytes = sizeof(envelope_t) + payloadLen;
            uint8_t *raw = static_cast<uint8_t *>(std::malloc(totalBytes));
            if (raw == NULL)
            {
                ctx->ok = false;
                return;
            }
            envelope_t *reply = reinterpret_cast<envelope_t *>(raw);
            *reply = *envelope;
            if (payloadLen > 0U)
            {
                uint8_t *payloadBuf = raw + sizeof(envelope_t);
                std::memcpy(payloadBuf, envelope->payload, payloadLen);
                reply->payload = payloadBuf;
                reply->payloadLen = static_cast<uint32_t>(payloadLen);
            }
            else
            {
                reply->payload = NULL;
                reply->payloadLen = 0U;
            }
            *ctx->outReply = reply;
        }
    }

    /** 双方都支持的 Envelope 版本（仅主线程调用，无锁单槽内联缓存） */
    uint32_t FTaskManager::envelopeVersion(uint32_t clientId)
    {
        if (clientId != 0U && clientId == this->m_cachedVersionClientId)
        {
            return this->m_cachedNegotiatedVersion;
        }
        const auto client = this->m_scriptEnvelopeVersions.find(clientId);
        if (client == this->m_scriptEnvelopeVersions.end())
        {
            return 0U;
        }
        const uint32_t version = std::min(this->m_envelopeVersion, client->second);
        this->m_cachedVersionClientId = clientId;
        this->m_cachedNegotiatedVersion = version;
        return version;
    }

    /** 同步阻塞等待直到完成（前 500us 零系统调用自旋，长耗时切换为条件变量 + 共享内存门控按需唤醒） */
    bool FTaskManager::sync(FSyncContext &ctx)
    {
        const std::shared_ptr<bool> alive = this->m_alive;
        this->m_waitSyncCount.fetch_add(1U, std::memory_order_acq_rel);

        struct FSyncCountGuard
        {
            FTaskManager *self;
            std::shared_ptr<bool> aliveFlag;
            ~FSyncCountGuard()
            {
                if (!*this->aliveFlag)
                {
                    return;
                }
                if (this->self->m_waitSyncCount.fetch_sub(1U, std::memory_order_acq_rel) == 1U)
                {
                    if (this->self->m_bRecvEnvelopeWrap.load(std::memory_order_acquire) ||
                        this->self->m_bOpenScript.load(std::memory_order_acquire) ||
                        this->self->m_bClosedScript.load(std::memory_order_acquire))
                    {
                        pApplication->systemManager()->threadDispatchService()->post(
                            &FTaskManager::onPlatformTaskDispatch, this->self);
                    }
                }
            }
        } countGuard{this, alive};

        auto spinDeadline = std::chrono::steady_clock::now() + std::chrono::microseconds(500);
        bool fastWaitArmed = false;

        while (!ctx.done)
        {
            if (!*alive)
            {
                return false;
            }

            const uint64_t wakeEpochBefore = this->m_syncWakeEpoch.load(std::memory_order_acquire);

            const bool hadDispatchWork = pApplication->systemManager()->threadDispatchService()->process();
            if (!*alive)
            {
                return false;
            }

            const bool hadQueuedWork = this->m_bRecvEnvelopeWrap.load(std::memory_order_acquire) ||
                                       this->m_bOpenScript.load(std::memory_order_acquire) ||
                                       this->m_bClosedScript.load(std::memory_order_acquire);
            if (hadQueuedWork)
            {
                this->implement();
                if (!*alive)
                {
                    return false;
                }
            }

            FHostConnectService *connectService = pApplication->connectManager()->hostConnectService();
            const bool hadFastActivity = connectService->poll();
            if (!*alive)
            {
                return false;
            }

            if (ctx.done)
            {
                break;
            }

            if (hadDispatchWork || hadQueuedWork || hadFastActivity)
            {
                if (fastWaitArmed)
                {
                    connectService->beginSyncWait();
                    fastWaitArmed = false;
                }
                spinDeadline = std::chrono::steady_clock::now() + std::chrono::microseconds(500);
                continue;
            }

#ifdef __EMSCRIPTEN__
            if (!connectService->waitForRequest())
            {
                break;
            }
#else
            if (std::chrono::steady_clock::now() < spinDeadline)
            {
                spinPause();
                continue;
            }

            /** 超出 500us 仍未收到回执：重新挂载共享内存唤醒门控并阻塞在条件变量，兼顾 0% CPU 与微秒级响应 */
            if (!fastWaitArmed)
            {
                connectService->endSyncWait();
                fastWaitArmed = true;
                if (connectService->poll() || ctx.done)
                {
                    continue;
                }
            }

            std::unique_lock<std::mutex> lock(this->m_syncWakeMutex);
            this->m_syncWakeCv.wait_for(lock, std::chrono::milliseconds(2), [&]()
                                        { return ctx.done || !*alive ||
                                                 this->m_syncWakeEpoch.load(std::memory_order_acquire) != wakeEpochBefore; });
#endif
        }

        return ctx.ok;
    }

    /** 编码并发送信封（仅主线程调用；32B 栈上包头 + 负载两段直写共享内存，零中间拷贝） */
    bool FTaskManager::send(uint32_t clientId, uint32_t version, envelope_t envelope)
    {
        envelope.version = version;

        uint8_t header[64];
        const uint32_t headerSize = envelope_encode_header(&envelope, header, static_cast<uint32_t>(sizeof(header)));
        if (headerSize == 0U)
        {
            return false;
        }
        return pApplication->connectManager()->sendBinaryPartsToScript(
            clientId, header, headerSize, envelope.payload, envelope.payloadLen);
    }

    /** 单向发送一帧信封（仅主线程调用） */
    bool FTaskManager::send(uint32_t clientId, const envelope_t &envelope)
    {
        if (!this->isMainThread() || !*this->m_alive)
        {
            return false;
        }
        const uint32_t version = this->envelopeVersion(clientId);
        const bool sent = version != 0U && this->send(clientId, version, envelope);
        /** 即使通道已经不可写，本地取消仍须完成尚未回调的等待项 */
        if (envelope.type == ENVELOPE_MESSAGE_CANCEL && envelope.id != 0ULL)
        {
            if (this->m_bRecvEnvelopeWrap.load(std::memory_order_acquire))
            {
                this->discardQueuedFrames(clientId, envelope.id, envelope.seq);
            }
            this->m_waitTasks.cancel(clientId, envelope.id, envelope.seq);
        }
        return sent;
    }

    /** 同步发送一帧信封并在主线程等待回复（仅主线程调用） */
    bool FTaskManager::sendSync(uint32_t clientId, const envelope_t &envelope, envelope_t **outReply)
    {
        if (outReply != NULL)
        {
            *outReply = NULL;
        }
        if (!this->isMainThread() || !*this->m_alive)
        {
            return false;
        }

#ifdef __EMSCRIPTEN__
        if (!pApplication->connectManager()->hostConnectService()->supportsSyncWait())
        {
            return false;
        }
#endif

        /** 同步发包前关闭服务端休眠门控、退出后恢复，避免高频同步回调期间客户端回执触发多余唤醒 */
        struct FSyncWaitGateGuard
        {
            bool active;
            std::shared_ptr<bool> aliveFlag;
            FSyncWaitGateGuard(bool inActive, std::shared_ptr<bool> inAlive)
                : active(inActive), aliveFlag(std::move(inAlive))
            {
                if (this->active)
                {
                    pApplication->connectManager()->hostConnectService()->beginSyncWait();
                }
            }
            ~FSyncWaitGateGuard()
            {
                if (this->active && *this->aliveFlag)
                {
                    pApplication->connectManager()->hostConnectService()->endSyncWait();
                }
            }
        } syncGate(this->m_waitSyncCount.load(std::memory_order_acquire) == 0U, this->m_alive);

        const std::shared_ptr<bool> alive = this->m_alive;
        FSyncContext ctx = {};
        ctx.outReply = outReply;
        uint64_t waitToken = 0ULL;
        if (!this->sendAsync(clientId, envelope, &FTaskManager::onSyncReply, &ctx, &waitToken))
        {
            return false;
        }
        const bool ok = this->sync(ctx);
        if (*alive && !ctx.done)
        {
            this->m_waitTasks.remove(waitToken);
        }
        return ok;
    }

    /** 异步发送一帧信封并可选注册单次回调（仅主线程调用） */
    bool FTaskManager::sendAsync(uint32_t clientId, const envelope_t &envelope, runtime_task_callback_t callback, void *userData, uint64_t *waitToken)
    {
        if (!this->isMainThread() || !*this->m_alive)
        {
            return false;
        }
        const uint32_t version = this->envelopeVersion(clientId);
        if (version == 0U)
        {
            return false;
        }

        uint64_t token = 0ULL;
        if (callback != NULL)
        {
            token = this->m_nextWaitToken++;
            if (token == 0ULL)
            {
                token = this->m_nextWaitToken++;
            }
            this->m_waitTasks.add(token, clientId, envelope, callback, userData);
            if (waitToken != NULL)
            {
                *waitToken = token;
            }
        }

        if (!this->send(clientId, version, envelope))
        {
            if (token != 0ULL)
            {
                this->m_waitTasks.remove(token);
            }
            return false;
        }
        return true;
    }
}
