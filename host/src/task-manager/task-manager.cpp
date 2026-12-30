#include "task-manager.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"
#include "event-manager/event-manager.h"
#include "runtime-api/runtime-internal.h"
#include "script-manager/script-manager.h"
#include "system-manager/system-manager.h"
#include <algorithm>
#include <random>
#include <utility>

namespace rapidlink
{

    namespace
    {
        /** JS number 53 位安全整数上限 */
        constexpr uint64_t kMaxSafeId = (UINT64_C(1) << 53) - 1ULL;
    }

    FTaskManager::FTaskManager()
        : m_streamService(this),
          m_eventService(this),
          m_taskId(2ULL),
          m_bClosedScript(false),
          m_bOpenScript(false),
          m_bRecvEnvelopeWrap(false)
    {
        // 不同进程从独立的随机起点递增，热路径无需系统调用。
        std::random_device random;
        const uint64_t high = random();
        m_lastCausalityId = (high << 32) | random();
    }

    /** 计数器回绕时跳过 0，保留 0 表示当前没有可继承的调用链。 */
    uint64_t FTaskManager::nextCausalityId()
    {
        if (++m_lastCausalityId == 0ULL)
        {
            ++m_lastCausalityId;
        }
        return m_lastCausalityId;
    }

    FTaskManager::~FTaskManager()
    {
        this->prepareDestroy();
    }

    /** 先停止受理并唤醒同步等待，再结算未派发的完成通知和仍在等待表中的请求。 */
    void FTaskManager::prepareDestroy()
    {
        if (this->m_stopping)
        {
            return;
        }
        this->m_stopping = true;
        this->notifySyncWaiters();
        // 已收到回复但尚未派发的回调同样持有 SDK 上下文，销毁时只能结算一次。
        for (const auto &item : this->m_asyncWork)
        {
            if (!item.wait.queued && item.wait.callback)
            {
                item.wait.invoke(item.clientId, nullptr);
            }
        }
        this->m_asyncWork.clear();
        this->m_asyncReplies.cancel();
        this->m_pendingInboundReplies.clear();
    }

    bool FTaskManager::clientInfo(uint32_t clientId, FClientRecord &outRecord) const
    {
        const auto it = this->m_clients.find(clientId);
        if (it == this->m_clients.end())
        {
            return false;
        }
        outRecord = it->second;
        return true;
    }

    std::vector<FClientRecord> FTaskManager::listClients() const
    {
        std::vector<FClientRecord> result;
        result.reserve(this->m_clients.size());
        for (const auto &kv : this->m_clients)
        {
            if (!kv.second.closing)
            {
                result.push_back(kv.second);
            }
        }
        std::sort(result.begin(), result.end(), [](const FClientRecord &a, const FClientRecord &b)
                  { return a.clientId < b.clientId; });
        return result;
    }

    /** 单帧按完整键移除，整流取消和断连利用键的排序一次清除连续区间。 */
    bool FTaskManager::takePendingInbound(uint32_t clientId, uint64_t id, uint64_t seq, bool allSeq)
    {
        const FReplyKey key{clientId, id, seq};
        auto &pending = this->m_pendingInboundReplies;
        if (!allSeq)
        {
            return pending.erase(key) != 0U;
        }
        auto first = pending.lower_bound(key);
        auto last = first;
        while (last != pending.end() && last->first.clientId == clientId && (!id || last->first.id == id))
        {
            ++last;
        }
        const bool taken = first != last;
        pending.erase(first, last);
        return taken;
    }

    /** 回复可能由异步续体发出，始终从原请求的登记项恢复调用链。 */
    bool FTaskManager::replyInbound(uint32_t clientId, const envelope_t &envelope)
    {
        if (this->m_stopping ||
            clientId == 0U || envelope.type != ENVELOPE_MESSAGE_RESPONSE || envelope.id == 0ULL)
        {
            return false;
        }
        const uint32_t version = this->envelopeVersion(clientId);
        if (version == 0U)
        {
            return false;
        }
        /** 先校验帧大小，超限时仍允许改发较小的错误回复。 */
        const auto pending = m_pendingInboundReplies.find({clientId, envelope.id, envelope.seq});
        if (pending == m_pendingInboundReplies.end())
        {
            return false;
        }
        envelope_t frame = envelope;
        frame.version = version;
        frame.causalityId = pending->second;
        frame.reserved = 0ULL;
        uint8_t header[ENVELOPE_HEADER_SIZE_VERSION1];
        const uint32_t headerSize = envelope_encode_header(&frame, header, static_cast<uint32_t>(sizeof(header)));
        if (headerSize == 0U || frame.payloadLen > kMaxWireFrameBytes - headerSize)
        {
            return false;
        }

        // 编码成功后才消耗回复资格，在发送可能引起重入前移除，避免重复回复。
        m_pendingInboundReplies.erase(pending);
        return pApplication->connectManager()->sendBinaryParts(
            clientId, header, headerSize, frame.payload, frame.payloadLen);
    }

    void FTaskManager::notifyMainThreadWork()
    {
        if (this->isInSyncWait())
        {
            this->notifySyncWaiters();
            return;
        }
        pApplication->systemManager()->threadDispatchService()->post(&FTaskManager::onPlatformTaskDispatch, this);
    }

    void FTaskManager::handleClientOpened(const FClientRecord &record)
    {
        {
            std::lock_guard<std::mutex> lock(this->m_globalMutex);
            this->m_openScripts.push_back(record);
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

    void FTaskManager::onConnectOpenEvent(void *userData, const FClientRecord *record)
    {
        static_cast<FTaskManager *>(userData)->handleClientOpened(*record);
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

        pApplication->eventManager()->on(EEventType::kConnect_Open, reinterpret_cast<void *>(&FTaskManager::onConnectOpenEvent), this);
        pApplication->eventManager()->on(EEventType::kConnect_Close, reinterpret_cast<void *>(&FTaskManager::onConnectCloseEvent), this);
        pApplication->eventManager()->on(EEventType::kConnect_RecvMsg, reinterpret_cast<void *>(&FTaskManager::onConnectRecvMsgEvent), this);
    }

    /** 流服务 */
    FTaskStreamService *FTaskManager::streamService()
    {
        return &this->m_streamService;
    }

    /** 事件服务 */
    FTaskEventService *FTaskManager::eventService()
    {
        return &this->m_eventService;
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

    void FTaskManager::releaseEnvelopeWrap(FEnvelopeWrap *wrap)
    {
        if (wrap == nullptr)
        {
            return;
        }
        wrap->clientId = 0U;
        wrap->envelope = {};
        constexpr size_t kPoolRetainCapacityBytes = 64U * 1024U;
        if (wrap->payload.capacity() > kPoolRetainCapacityBytes)
        {
            std::vector<uint8_t>().swap(wrap->payload);
        }
        else
        {
            wrap->payload.clear();
        }
        this->m_wrapPool.release(wrap);
    }

    void FTaskManager::discardQueuedFrames(uint32_t clientId, const envelope_t *cancel, bool deferredOnly)
    {
        std::lock_guard<std::mutex> lock(this->m_recvEnvelopeMutex);
        for (auto *queue : {&this->m_recvEnvelopeWraps, &this->m_deferred})
        {
            if (deferredOnly && queue != &this->m_deferred)
            {
                continue;
            }
            auto end = std::remove_if(queue->begin(), queue->end(), [&](FEnvelopeWrap *wrap) {
                const envelope_t &frame = wrap->envelope;
                if (wrap->clientId != clientId ||
                    (cancel && (frame.version != cancel->version || frame.type == ENVELOPE_MESSAGE_CANCEL ||
                                frame.id != cancel->id || (cancel->seq != 0ULL && frame.seq != cancel->seq))))
                {
                    return false;
                }
                this->releaseEnvelopeWrap(wrap);
                return true;
            });
            queue->erase(end, queue->end());
        }
        this->m_bRecvEnvelopeWrap.store(!this->m_recvEnvelopeWraps.empty(), std::memory_order_release);
    }

    void FTaskManager::deferInbound(FEnvelopeWrap *wrap)
    {
        auto &queue = this->m_deferred;
        if (queue.empty() || queue.back()->order < wrap->order)
        {
            queue.push_back(wrap);
        }
        else
        {
            /** 恢复中的前序任务又触发子调用，不能把剩余帧放到回复后的业务之后。 */
            auto pos = std::lower_bound(queue.begin(), queue.end(), wrap->order,
                                        [](const FEnvelopeWrap *item, uint64_t order)
                                        { return item->order < order; });
            queue.insert(pos, wrap);
        }
        this->m_hasDeferred = true;
    }

    void FTaskManager::handleRecvMessage(uint32_t clientId, const uint8_t *data, uint32_t len)
    {
        envelope_t envelope = {};
        if (envelope_decode(data, len, &envelope) != ENVELOPE_TRUE)
        {
            return;
        }

        /** 取消可撤销尚未派发的请求和回复，包括调用期间延期的帧。 */
        if (envelope.type == ENVELOPE_MESSAGE_CANCEL)
        {
            this->discardQueuedFrames(clientId, &envelope);
        }

        // 代次在接收时固定。即使帧等到新调用压栈之后才派发，也能识别它先于该调用到达。
        const uint64_t generation = this->m_callGeneration.load(std::memory_order_acquire);
        const bool direct = this->isMainThread();
        uint64_t order = 0ULL;
        if (direct && this->m_stopping)
        {
            return;
        }
        /** 前序回调可能同步重入并再次轮询。只有无需先处理积压时，快通道才能直接派发。 */
        const bool canDispatch = direct && !this->m_collecting && !this->m_syncCalls.done();
        if (canDispatch &&
            !this->m_bRecvEnvelopeWrap.load(std::memory_order_acquire) &&
            !this->m_bOpenScript.load(std::memory_order_acquire) &&
            !this->m_bClosedScript.load(std::memory_order_acquire) &&
            (this->m_syncCalls.active() || !this->m_hasDeferred))
        {
            order = ++this->m_inboundOrder;
            if (this->tryDispatch(clientId, &envelope, generation, order))
            {
                return;
            }
        }

        FEnvelopeWrap *wrap = this->m_wrapPool.acquire();
        wrap->clientId = clientId;
        /** 同一次 poll 可能在收到回执后继续上交帧。留给上层处理，不在已结束的层内派发。 */
        wrap->generation = generation;
        wrap->order = order;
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
            if (order)
            {
                this->deferInbound(wrap);
                return;
            }
            this->m_recvEnvelopeWraps.push_back(wrap);
            this->m_bRecvEnvelopeWrap.store(true, std::memory_order_release);
        }

        /** 当前帧已入队，重入时收到的后续帧会排在它之后。 */
        if (canDispatch)
        {
            this->implement();
            return;
        }
        this->notifyMainThreadWork();
    }

    /** 在主线程统一处理接收队列与连接事件（返回本次是否实际消费了事件） */
    bool FTaskManager::implement()
    {
        if (this->m_stopping || this->m_collecting || this->m_syncCalls.done())
        {
            return false;
        }
        bool hadActivity = false;

        /** 逐条登记，避免 onOpen 重入时，后续连接的打开事件被外层批次隐藏。 */
        while (this->m_bOpenScript.load(std::memory_order_acquire))
        {
            FClientRecord item;
            {
                std::lock_guard<std::mutex> lock(this->m_globalMutex);
                item = std::move(this->m_openScripts.front());
                this->m_openScripts.pop_front();
                this->m_bOpenScript.store(!this->m_openScripts.empty(), std::memory_order_release);
            }
            hadActivity = true;
            const uint32_t clientId = item.clientId;
            this->m_clients[clientId] = std::move(item);
            runtime_dispatch_open(clientId);
            if (this->m_stopping || this->m_syncCalls.done())
            {
                return hadActivity;
            }
        }

        if (this->m_bClosedScript.load(std::memory_order_acquire))
        {
            std::vector<uint32_t> closedScripts;
            {
                std::lock_guard<std::mutex> lock(this->m_globalMutex);
                closedScripts.swap(this->m_closedScripts);
                this->m_bClosedScript.store(false, std::memory_order_release);
            }
            // 本批只更新状态和排队。任何回调重入前，所有已断开连接都必须停止发送并解除同步等待。
            for (uint32_t closedClientId : closedScripts)
            {
                hadActivity = true;
                const auto it = this->m_clients.find(closedClientId);
                if (it == this->m_clients.end() || it->second.closing)
                {
                    continue;
                }
                it->second.closing = true;
                if (this->m_hasDeferred)
                {
                    this->discardQueuedFrames(closedClientId);
                }
                this->takePendingInbound(closedClientId, 0ULL, 0ULL, true);
                FDispatchScope scope(this->m_dispatchDepth);
                this->cancelCalls(closedClientId);
                // 已匹配回复和本次取消都排在关闭通知之前。同步栈退出后由 leaveSync 唤醒。
                this->m_asyncWork.emplace_back(closedClientId);
            }
#ifndef __EMSCRIPTEN__
            // 回调内重入轮询时，本轮不能 drainAsync。即使没有待取消的请求也要唤醒关闭通知。
            if (this->m_dispatchDepth && !this->m_syncCalls.active() && !this->m_asyncWork.empty())
            {
                this->notifyMainThreadWork();
            }
#endif
        }

        if (this->m_stopping || this->m_syncCalls.done())
        {
            return hadActivity;
        }

        if (this->drainAsync())
        {
            hadActivity = true;
            if (this->m_stopping)
            {
                return hadActivity;
            }
        }

        if ((!this->m_syncCalls.active() && this->m_hasDeferred) ||
            this->m_bRecvEnvelopeWrap.load(std::memory_order_acquire))
        {
            /** 连续调用之间不恢复旧任务，普通派发时按原顺序先处理延期帧。 */
            std::unique_lock<std::mutex> lock(this->m_recvEnvelopeMutex);
            auto &incoming = this->m_recvEnvelopeWraps;
            size_t remaining = incoming.size() + (this->m_syncCalls.active() ? 0U : this->m_deferred.size());
            this->m_hasDeferred = !this->m_deferred.empty();
            while (remaining > 0U)
            {
                auto &queue = !this->m_syncCalls.active() && !this->m_deferred.empty() ? this->m_deferred : incoming;
                if (queue.empty())
                {
                    break;
                }
                hadActivity = true;
                FEnvelopeWrap *wrap = queue.front();
                queue.pop_front();
                --remaining;
                this->m_hasDeferred = !this->m_deferred.empty();
                this->m_bRecvEnvelopeWrap.store(!incoming.empty(), std::memory_order_release);
                lock.unlock();

                if (!wrap->order)
                {
                    wrap->order = ++this->m_inboundOrder;
                }
                const bool consumed = this->tryDispatch(wrap->clientId, &wrap->envelope, wrap->generation, wrap->order);
                if (this->m_stopping)
                {
                    return hadActivity;
                }
                if (consumed)
                {
                    this->releaseEnvelopeWrap(wrap);
                }
                lock.lock();
                if (!consumed)
                {
                    this->deferInbound(wrap);
                }
                if (this->m_syncCalls.done())
                {
                    break;
                }
            }
        }
        return hadActivity;
    }

    /** 按消息类型互斥派发单条信封 */
    bool FTaskManager::tryDispatch(uint32_t clientId, const envelope_t *envelope, uint64_t generation, uint64_t order)
    {
        /** 握手完成后，业务与控制消息都使用该连接选定的版本。 */
        const auto client = this->m_clients.find(clientId);
        if (client == this->m_clients.end() || client->second.closing || envelope->version != client->second.envelopeProtoVersion)
        {
            return true;
        }
        const bool syncFlag = client->second.syncFlag;
        if (envelope->type == ENVELOPE_MESSAGE_REQUEST &&
            pApplication->scriptManager()->onRequest(clientId, envelope))
        {
            return true;
        }
        if (envelope->type == ENVELOPE_MESSAGE_CANCEL)
        {
            /** 后台取消到达时，主线程可能正在锁外判断是否延期，故在消费取消时复查延期队列。 */
            if (this->m_hasDeferred)
            {
                this->discardQueuedFrames(clientId, envelope, true);
            }
            this->takePendingInbound(clientId, envelope->id, envelope->seq, envelope->seq == 0ULL);
            if (!this->cancelCalls(clientId, envelope->id, envelope->seq))
            {
                runtime_dispatch_cancel(clientId, envelope);
            }
            return true;
        }
        if (envelope->type == ENVELOPE_MESSAGE_RESPONSE)
        {
            auto *level = this->m_syncCalls.find(clientId, envelope->id, envelope->seq);
            if (!level)
            {
                /** 异步回复不受当前同步连接限制。无匹配、重复或迟到的回复直接丢弃。 */
                FAsyncReplies::FWait wait;
                if (this->m_asyncReplies.take({clientId, envelope->id, envelope->seq}, generation, wait))
                {
                    this->completeAsync(clientId, wait, envelope);
                }
                return true;
            }
            if (generation < level->generation || level->done || level->replyOrder)
            {
                return true;
            }
            if (level != this->m_syncCalls.top())
            {
                /** 子层退出后，父层按原顺序处理前序业务和这条提前回复。 */
                level->replyOrder = order;
                return false;
            }
            level->complete(*envelope);
            return true;
        }
        // 未获准重入的同步请求不能排队等候，直接回错，不占用入站回复表。
        const auto deferOrReject = [&]() {
            if (!(envelope->ctrl & ENVELOPE_CTRL_SYNC))
            {
                return false;
            }
            static const uint8_t busy[] = {'B', 'u', 's', 'y'};
            envelope_t reply = *envelope;
            reply.type = ENVELOPE_MESSAGE_RESPONSE;
            reply.ctrl = ENVELOPE_CTRL_ERROR;
            reply.payload = busy;
            reply.payloadLen = sizeof(busy);
            send(clientId, envelope->version, reply);
            return true;
        };
        if (!m_syncCalls.accepts(clientId, generation, *envelope))
        {
            return deferOrReject();
        }
        const bool asyncRequest = (envelope->ctrl & (ENVELOPE_CTRL_EXPECT_REPLY | ENVELOPE_CTRL_SYNC)) == ENVELOPE_CTRL_EXPECT_REPLY;
        if (m_syncCalls.active() && syncFlag && asyncRequest)
        {
            return false;
        }
        /** 同一条流或订阅按序派发。步进帧等待回执时，先完成它依赖的前序帧，
         *  避免双方互等。其他会话和普通任务继续延期。 */
        if (this->m_syncCalls.active() && this->m_hasDeferred &&
            (envelope->type == ENVELOPE_MESSAGE_STREAM || envelope->type == ENVELOPE_MESSAGE_EVENT))
        {
            while (this->m_hasDeferred)
            {
                FEnvelopeWrap *prior;
                {
                    std::lock_guard<std::mutex> lock(this->m_recvEnvelopeMutex);
                    auto &queue = this->m_deferred;
                    const auto it = std::find_if(queue.begin(), queue.end(), [&](const FEnvelopeWrap *item)
                                                 { return item->order < order && item->clientId == clientId && item->envelope.type == envelope->type &&
                                                          item->envelope.id == envelope->id; });
                    if (it == queue.end())
                    {
                        break;
                    }
                    if ((envelope->ctrl & ENVELOPE_CTRL_EXPECT_REPLY) == 0U)
                    {
                        return false;
                    }
                    prior = *it;
                    queue.erase(it);
                    this->m_hasDeferred = !queue.empty();
                }
                this->dispatchBusiness(clientId, &prior->envelope);
                if (this->m_stopping)
                {
                    return true;
                }
                this->releaseEnvelopeWrap(prior);
                if (this->envelopeVersion(clientId) == 0U)
                {
                    return true;
                }
                if (!this->m_syncCalls.accepts(clientId, generation, *envelope))
                {
                    return deferOrReject();
                }
            }
        }
        this->dispatchBusiness(clientId, envelope);
        return true;
    }

    /** 只在通过调度检查后进入业务回调。先登记回复资格，允许处理器当场回复并发起同步子调用。 */
    void FTaskManager::dispatchBusiness(uint32_t clientId, const envelope_t *envelope)
    {
        FDispatchScope scope(this->m_dispatchDepth);
        FCausalityScope chain(m_dispatchCausalityId, envelope->causalityId);
        const bool expectReply = (envelope->ctrl & ENVELOPE_CTRL_EXPECT_REPLY) != 0U && envelope->id != 0ULL;
        if (expectReply)
        {
            this->m_pendingInboundReplies.emplace(FReplyKey{clientId, envelope->id, envelope->seq}, envelope->causalityId);
        }
        if (envelope->type == ENVELOPE_MESSAGE_REQUEST)
        {
            runtime_dispatch_task(clientId, envelope);
        }
        else if (envelope->type == ENVELOPE_MESSAGE_STREAM)
        {
            runtime_dispatch_stream(clientId, envelope);
        }
        else if (envelope->type == ENVELOPE_MESSAGE_EVENT)
        {
            this->m_eventService.handleEvent(clientId, envelope);
        }
        /** 等待中的反向调用不能靠延期回调回包，否则双方将互等。正常派发仍可延迟回复。 */
        if (expectReply && this->m_syncCalls.active() && !this->m_stopping &&
            this->m_pendingInboundReplies.count({clientId, envelope->id, envelope->seq}))
        {
            static const char message[] = "Deferred reply is not supported during synchronous reentrant wait; reply synchronously";
            const runtime_reply_options_t error = {clientId, envelope->id, envelope->seq,
                                                   sizeof(message) - 1U, reinterpret_cast<const uint8_t *>(message)};
            runtime_reply_error(&error);
        }
    }

    /** 连接层在握手时已协商版本，断连中的记录仅供身份查询。 */
    uint32_t FTaskManager::envelopeVersion(uint32_t clientId) const
    {
        const auto it = this->m_clients.find(clientId);
        return it == this->m_clients.end() || it->second.closing ? 0U : it->second.envelopeProtoVersion;
    }

    /** 编码并发送信封（仅主线程调用；48B 栈上包头 + 负载两段直写共享内存，零中间拷贝） */
    bool FTaskManager::send(uint32_t clientId, uint32_t version, envelope_t envelope)
    {
        envelope.version = version;
        envelope.reserved = 0ULL;
        if (!(envelope.ctrl & ENVELOPE_CTRL_EXPECT_REPLY) &&
            envelope.type != ENVELOPE_MESSAGE_CANCEL && envelope.type != ENVELOPE_MESSAGE_RESPONSE)
        {
            envelope.causalityId = nextCausalityId();
        }

        uint8_t header[ENVELOPE_HEADER_SIZE_VERSION1];
        const uint32_t headerSize = envelope_encode_header(&envelope, header, static_cast<uint32_t>(sizeof(header)));
        if (headerSize == 0U)
        {
            return false;
        }
        return pApplication->connectManager()->sendBinaryParts(
            clientId, header, headerSize, envelope.payload, envelope.payloadLen);
    }

    /** 单向发送一帧信封（仅主线程调用） */
    bool FTaskManager::send(uint32_t clientId, const envelope_t &envelope)
    {
        if (!clientId || this->m_stopping)
        {
            return false;
        }
        FRuntimeActiveScope activeScope;
        const uint32_t version = this->envelopeVersion(clientId);
        this->sendPrecedingFrames(clientId, envelope);
        const bool sent = !this->m_stopping && version != 0U && this->send(clientId, version, envelope);
        /** 即使通道已经不可写，本地取消仍须完成尚未回调的等待项并撤销同键入站回复资格 */
        if (envelope.type == ENVELOPE_MESSAGE_CANCEL && envelope.id != 0ULL)
        {
            this->takePendingInbound(clientId, envelope.id, envelope.seq, envelope.seq == 0ULL);
            envelope_t cancel = envelope;
            cancel.version = version;
            this->discardQueuedFrames(clientId, &cancel);
            this->cancelCalls(clientId, envelope.id, envelope.seq);
        }
        return sent;
    }

    /** 恢复本层的业务帧，提前回复作为最后一帧。逐帧走正常派发，遇到新的子调用可再次延期。 */
    void FTaskManager::resumeInbound()
    {
        auto &level = *this->m_syncCalls.top();
        if (!this->m_hasDeferred)
        {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(this->m_recvEnvelopeMutex);
            auto &queue = this->m_deferred;
            auto end = std::stable_partition(queue.begin(), queue.end(), [&](const FEnvelopeWrap *item)
                                             {
                if (item->clientId != level.clientId || item->generation < level.generation)
                {
                    return false;
                }
                if (item->envelope.type == ENVELOPE_MESSAGE_RESPONSE)
                {
                    return item->order == level.replyOrder;
                }
                return !level.replyOrder || item->order < level.replyOrder; });
            if (end == queue.begin())
            {
                return;
            }
            this->m_recvEnvelopeWraps.insert(this->m_recvEnvelopeWraps.begin(), queue.begin(), end);
            queue.erase(queue.begin(), end);
            this->m_hasDeferred = !queue.empty();
            this->m_bRecvEnvelopeWrap.store(true, std::memory_order_release);
            /** 回复也重新走 tryDispatch。若前序业务产生新的子调用，回复将再次延期。 */
            level.replyOrder = 0ULL;
        }
        this->notifyMainThreadWork();
    }
} // namespace rapidlink
