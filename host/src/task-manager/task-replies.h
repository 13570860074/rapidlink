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

        bool operator<(const FReplyKey &other) const
        {
            return std::tie(clientId, id, seq) < std::tie(other.clientId, other.id, other.seq);
        }
    };

    /** 主线程的异步回复表。只保存回复所需信息，不持有帧载荷或同步调用层。 */
    class FAsyncReplies
    {
    public:
        struct FWait
        {
            uint64_t generation;
            runtime_task_callback_t callback;
            void *userData;
            bool queued;

            void invoke(uint32_t clientId, const envelope_t *reply) const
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

        bool add(const FReplyKey &key, const FWait &wait)
        {
            return m_pending.emplace(key, wait).second;
        }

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
