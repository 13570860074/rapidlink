#include "task-manager.h"
#include "dispatch/runtime-internal.h"
#include <algorithm>

namespace rapidlink
{
    /** 发送和回调可能晚于调用方缓冲区的生命周期，队列节点必须独立持有载荷。 */
    FTaskManager::FAsyncWork::FAsyncWork(uint32_t client, const FAsyncReplies::FWait &item, const envelope_t *source)
        : clientId(client), wait(item)
    {
        if (source)
        {
            frame = *source;
            if (source->payloadLen)
            {
                payload.assign(source->payload, source->payload + source->payloadLen);
            }
            frame.payload = payload.empty() ? nullptr : payload.data();
        }
    }

    /** 将发送或完成通知追加到主线程队列，空队列首次变为非空时请求调度。 */
    void FTaskManager::queueAsync(uint32_t clientId, const FAsyncReplies::FWait &wait, const envelope_t *frame)
    {
        m_asyncWork.emplace_back(clientId, wait, frame);
#ifndef __EMSCRIPTEN__
        // 同步等待由最外层 leaveSync 唤醒。WASM 的 post 会内联执行，交给 runtime_poll。
        if (m_asyncWork.size() == 1U && !m_syncCalls.active())
        {
            try
            {
                notifyMainThreadWork();
            }
            catch (...)
            {
                // 尚未受理的发送必须与等待表一起撤销。已受理的完成通知保留到下一次 poll。
                if (wait.queued)
                {
                    m_asyncWork.pop_back();
                    throw;
                }
            }
        }
#endif
    }

    /** 专属回调、取消通知和兜底回复三者互斥，业务回调只收到过滤后的消息视图。 */
    static void dispatchCompletion(uint32_t clientId, const FAsyncReplies::FWait &wait, const envelope_t *reply)
    {
        if (wait.callback)
        {
            const auto message = reply ? runtime_message_view(*reply) : runtime_envelope_t{};
            wait.invoke(clientId, reply ? &message : nullptr);
        }
        else if (reply && reply->type == ENVELOPE_MESSAGE_CANCEL)
        {
            runtime_dispatch_cancel(clientId, reply);
        }
        else if (reply)
        {
            runtime_dispatch_reply(clientId, reply);
        }
    }

    /** 等待表已经摘除该键。直达路径不复制载荷，重入或已有积压时才保留快照。 */
    void FTaskManager::completeAsync(uint32_t clientId, const FAsyncReplies::FWait &wait, const envelope_t *reply)
    {
        if (!m_stopping && (m_syncCalls.active() || m_dispatchDepth || !m_asyncWork.empty()))
        {
            queueAsync(clientId, wait, reply);
            return;
        }
        FDispatchScope scope(m_dispatchDepth);
        dispatchCompletion(clientId, wait, reply);
    }

    /** 正常调度每轮只取已有工作。调用用户代码前先摘下节点，允许取消、断连和销毁。 */
    bool FTaskManager::drainAsync()
    {
        if (m_syncCalls.active() || m_dispatchDepth || m_asyncWork.empty())
        {
            return false;
        }
        FDispatchScope scope(m_dispatchDepth);
        size_t remaining = m_asyncWork.size();
        while (!m_stopping && !m_asyncWork.empty() && remaining--)
        {
            std::list<FAsyncWork> current;
            current.splice(current.begin(), m_asyncWork, m_asyncWork.begin());
            auto &work = current.front();
            if (work.close)
            {
                // 身份保留至最后一个关闭回调返回。回调可以重入并改变连接表布局。
                m_eventService.unregisterClient(work.clientId);
                if (!m_stopping)
                {
                    runtime_dispatch_close(work.clientId);
                }
                if (m_cachedClient.clientId == work.clientId)
                {
                    m_cachedClient.clientId = 0U;
                }
                m_clients.erase(work.clientId);
            }
            else if (work.wait.queued)
            {
                sendQueued(work);
            }
            else
            {
                dispatchCompletion(work.clientId, work.wait, work.frame.type ? &work.frame : nullptr);
            }
        }
#ifndef __EMSCRIPTEN__
        if (!m_asyncWork.empty() && !m_stopping)
        {
            notifyMainThreadWork();
        }
#endif
        return true;
    }

    /** 实际发送时更新回复匹配代次，排队期间到达的旧帧不能完成本次调用。 */
    void FTaskManager::sendQueued(FAsyncWork &work)
    {
        const FReplyKey key{work.clientId, work.frame.id, work.frame.seq};
        m_asyncReplies.markSent(key, ++m_callGeneration);
        if (!send(work.clientId, work.frame.version, work.frame))
        {
            FAsyncReplies::FWait wait;
            if (m_asyncReplies.take(key, m_callGeneration.load(), wait))
            {
                // 延期受理后无法再用 API 返回值报告发送失败。
                envelope_t cancel = {};
                cancel.version = work.frame.version;
                cancel.type = ENVELOPE_MESSAGE_CANCEL;
                cancel.id = key.id;
                cancel.seq = key.seq;
                completeAsync(work.clientId, wait, wait.callback ? nullptr : &cancel);
            }
        }
    }

    /** 同一条流或订阅的后续同步帧和单向帧必须先发出其依赖的前序帧。 */
    void FTaskManager::sendPrecedingFrames(uint32_t clientId, const envelope_t &frame)
    {
        if (frame.type != ENVELOPE_MESSAGE_STREAM && frame.type != ENVELOPE_MESSAGE_EVENT)
        {
            return;
        }
        while (!m_stopping && !m_asyncWork.empty())
        {
            auto it = std::find_if(m_asyncWork.begin(), m_asyncWork.end(), [&](const FAsyncWork &item) {
                return item.wait.queued && item.clientId == clientId && item.frame.type == frame.type &&
                       item.frame.id == frame.id;
            });
            if (it == m_asyncWork.end())
            {
                break;
            }
            std::list<FAsyncWork> current;
            current.splice(current.begin(), m_asyncWork, it);
            sendQueued(current.front());
        }
    }

    /** 移除仍在排队的发送项，已完成匹配的通知保持原来的派发顺序。 */
    bool FTaskManager::cancelCalls(uint32_t clientId, uint64_t id, uint64_t seq)
    {
        const bool syncMatched = m_syncCalls.cancel(clientId, id, seq);
        m_asyncWork.remove_if([&](const FAsyncWork &item) {
            return item.wait.queued && item.clientId == clientId && (!id || item.frame.id == id) &&
                   (!seq || item.frame.seq == seq);
        });
        const bool asyncMatched =
            m_asyncReplies.cancel(clientId, id, seq, [&](uint32_t client, const FAsyncReplies::FWait &wait) {
                completeAsync(client, wait, nullptr);
            });
        return syncMatched || asyncMatched;
    }

    /** 异步请求使用独立的调用链，先占用回复键，再根据当前主线程状态立即发送或排队。 */
    bool FTaskManager::sendAsync(uint32_t clientId, const envelope_t &envelope, runtime_task_callback_t callback,
                                 void *userData)
    {
        if (m_stopping)
        {
            return false;
        }
        FRuntimeActiveScope activeScope;
        const uint32_t version = envelopeVersion(clientId);
        if (!version || !(envelope.ctrl & ENVELOPE_CTRL_EXPECT_REPLY))
        {
            return false;
        }
        const bool queued = m_syncCalls.active() || m_dispatchDepth || !m_asyncWork.empty();
        envelope_t frame = envelope;
        frame.version = version;
        frame.causalityId = nextCausalityId();
        // 排队成功后调用者就会收到成功结果，因此能提前判断的编码和长度错误必须在此拒绝。
        if (queued)
        {
            uint8_t header[ENVELOPE_HEADER_SIZE_VERSION1];
            const auto size = envelope_encode_header(&frame, header, sizeof(header));
            if (!size || frame.payloadLen > kMaxWireFrameBytes - size)
            {
                return false;
            }
        }
        const FReplyKey key{clientId, frame.id, frame.seq};
        const FAsyncReplies::FWait wait{++m_callGeneration, callback, userData, queued};
        if (!m_asyncReplies.add(key, wait))
        {
            return false;
        }
        // 入队复制或立即发送失败时，调用方会释放 userData，不能留下可触发的回调。
        try
        {
            if (queued)
            {
                queueAsync(clientId, wait, &frame);
                return true;
            }
            if (send(clientId, version, frame))
            {
                return true;
            }
        }
        catch (...)
        {
            // 与发送返回 false 使用同一条撤销路径。
        }
        m_asyncReplies.erase(key);
        return false;
    }
} // namespace rapidlink
