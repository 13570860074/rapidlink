#ifndef FTASKWAITLIST_H
#define FTASKWAITLIST_H

#include "runtime-sdk.h"
#include <algorithm>
#include <vector>

namespace runtime
{

/** 主线程等待表。先移除等待项再回调，允许回调内发起新任务或再次取消。 */
class FTaskWaitList
{
    /** 单条挂起等待匹配的请求/流/事件记录 */
    struct FWaitTask
    {
        uint64_t token;
        uint32_t clientId;
        uint64_t taskId;
        uint64_t seq;
        runtime_task_callback_t callback;
        void *userData;

        /** 安全调用用户回调，吞掉异常避免破坏主线程派发循环 */
        void invoke(const envelope_t *reply) const
        {
            try
            {
                this->callback(this->userData, this->clientId, reply);
            }
            catch (...)
            {
            }
        }
    };

    std::vector<FWaitTask> m_tasks;

public:
    /** 登记一条待匹配 RESPONSE 的等待项 */
    void add(uint64_t token, uint32_t clientId, const envelope_t &envelope,
             runtime_task_callback_t callback, void *userData)
    {
        this->m_tasks.push_back({token, clientId, envelope.id, envelope.seq, callback, userData});
    }

    /** 发送提交失败，回调所有权仍由调用方持有。 */
    void remove(uint64_t token)
    {
        for (auto it = this->m_tasks.begin(); it != this->m_tasks.end(); ++it)
        {
            if (it->token == token)
            {
                this->m_tasks.erase(it);
                return;
            }
        }
    }

    /** 消费一条匹配的 RESPONSE 信封并触发回调；命中返回 true */
    bool reply(uint32_t clientId, const envelope_t &envelope)
    {
        for (auto it = this->m_tasks.begin(); it != this->m_tasks.end(); ++it)
        {
            if (it->clientId == clientId && it->taskId == envelope.id && it->seq == envelope.seq)
            {
                const FWaitTask matched = *it;
                this->m_tasks.erase(it);
                matched.invoke(&envelope);
                return true;
            }
        }
        return false;
    }

    /** seq 为 0 时取消整个任务，taskId 为 0 时取消该连接的全部等待项。 */
    bool cancel(uint32_t clientId, uint64_t taskId = 0ULL, uint64_t seq = 0ULL)
    {
        std::vector<FWaitTask> cancelled;
        auto end = std::remove_if(this->m_tasks.begin(), this->m_tasks.end(), [&](const FWaitTask &item) {
            if (item.clientId != clientId || (taskId != 0ULL && item.taskId != taskId) ||
                (seq != 0ULL && item.seq != seq))
            {
                return false;
            }
            cancelled.push_back(item);
            return true;
        });
        this->m_tasks.erase(end, this->m_tasks.end());
        for (const FWaitTask &item : cancelled)
        {
            item.invoke(NULL);
        }
        return !cancelled.empty();
    }

    /** 清空全部剩余等待项并以 NULL 信封通知取消 */
    void clear()
    {
        std::vector<FWaitTask> pending;
        pending.swap(this->m_tasks);
        for (const FWaitTask &item : pending)
        {
            item.invoke(NULL);
        }
    }
};

} // namespace runtime

#endif
