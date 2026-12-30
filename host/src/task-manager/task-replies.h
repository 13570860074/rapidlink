#ifndef FTASKREPLIES_H
#define FTASKREPLIES_H

#include "runtime-sdk.h"
#include <algorithm>
#include <map>
#include <tuple>
#include <vector>

namespace rapidlink
{
    /** 任务按连接和 ID 匹配，流与事件还需精确匹配帧序号。 */
    struct FReplyKey
    {
        uint32_t clientId;
        uint64_t id;
        uint64_t seq;

        /** 排序使同连接、同 ID 的帧连续存放，支持从 lower_bound 开始批量取消。 */
        bool operator<(const FReplyKey &other) const
        {
            return std::tie(clientId, id, seq) < std::tie(other.clientId, other.id, other.seq);
        }
    };

    /** 主线程的异步回复表。只保存回复所需信息，不持有帧载荷或同步调用层。 */
    class FAsyncReplies
    {
    public:
        /** 一次已受理的异步调用，从入队到实际发送期间持续占用匹配键。 */
        struct FWait
        {
            /** 延期阶段记录提交顺序，真正发送时更新为可接受回复的最早代次。 */
            uint64_t generation;
            /** 可为空，此时匹配的回复交给全局 onReply。 */
            runtime_task_callback_t callback;
            /** 调用方传入的上下文，保持有效直到完成回调返回。 */
            void *userData;
            /** 为 true 时尚未发送，不能用收到的同键回复完成本项。 */
            bool queued;

            void invoke(uint32_t clientId, const runtime_envelope_t *reply) const
            {
                try
                {
                    callback(userData, clientId, reply);
                }
                catch (...)
                {
                    /** 单个回调的异常不能打断批量清理。 */
                }
            }
        };

        /** 只接受新的匹配键，重复提交不能覆盖原有回调。 */
        bool add(const FReplyKey &key, const FWait &wait)
        {
            return m_pending.emplace(key, wait).second;
        }

        /** 立即发送失败时撤销登记，调用方直接通过提交结果获知失败。 */
        void erase(const FReplyKey &key) { m_pending.erase(key); }

        /** 排队时已占用键，真正发送后才允许匹配回复。 */
        void markSent(const FReplyKey &key, uint64_t generation)
        {
            auto &wait = m_pending.at(key);
            wait.queued = false;
            wait.generation = generation;
        }

        /** 先移除再派发，允许回调中取消、重入或销毁宿主。 */
        bool take(const FReplyKey &key, uint64_t generation, FWait &wait)
        {
            const auto it = m_pending.find(key);
            if (it == m_pending.end() || it->second.queued || generation < it->second.generation)
            {
                return false;
            }
            wait = it->second;
            m_pending.erase(it);
            return true;
        }

        /** 取消一帧、整条流、整条连接或全部等待。无专属回调的取消仍交给 onCancel。 */
        template <typename Complete>
        bool cancel(uint32_t clientId, uint64_t id, uint64_t seq, Complete complete)
        {
            using FEntry = std::pair<uint32_t, FWait>;
            std::vector<FEntry> callbacks;
            auto it = m_pending.lower_bound({clientId, id, seq});
            while (it != m_pending.end() && (!clientId || it->first.clientId == clientId) &&
                   (!id || it->first.id == id) && (!seq || it->first.seq == seq))
            {
                if (it->second.callback)
                {
                    it->second.queued = false;
                    callbacks.emplace_back(it->first.clientId, it->second);
                }
                it = m_pending.erase(it);
            }
            /** 批量失败按提交顺序通知，遍历回复表期间不执行用户代码。 */
            std::sort(callbacks.begin(), callbacks.end(), [](const FEntry &a, const FEntry &b)
                      { return a.second.generation < b.second.generation; });
            for (const auto &entry : callbacks)
            {
                complete(entry.first, entry.second);
            }
            return !callbacks.empty();
        }

        /** 销毁时直接用空回复结算剩余专属回调，不再向主线程追加工作。 */
        bool cancel(uint32_t clientId = 0U, uint64_t id = 0ULL, uint64_t seq = 0ULL)
        {
            return cancel(clientId, id, seq, [](uint32_t client, const FWait &wait) {
                wait.invoke(client, nullptr);
            });
        }

    private:
        std::map<FReplyKey, FWait> m_pending;
    };
} // namespace rapidlink

#endif
