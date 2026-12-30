#ifndef FTASKCALLSTACK_H
#define FTASKCALLSTACK_H

#include "envelope.h"

namespace rapidlink
{
    /** 仅记录主线程的同步调用。每层由 sendSync 在栈上持有，退出顺序由 C++ 调用栈保证。 */
    class FTaskCallStack
    {
    public:
        struct FLevel
        {
            FLevel *parent = nullptr;
            uint32_t clientId = 0U;
            uint32_t depth = 0U;
            uint64_t id = 0ULL;
            uint64_t seq = 0ULL;
            uint64_t generation = 0ULL;
            /** 提前回复在延期队列中的位置，隔离回复之后到达的业务。 */
            uint64_t replyOrder = 0ULL;
            bool done = false;
            bool ok = false;
            envelope_t **outReply = nullptr;

            void complete(const envelope_t &reply);
        };

        FLevel *top() const { return m_top; }
        uint32_t depth() const { return m_top ? m_top->depth : 0U; }
        bool active() const { return m_top != nullptr; }
        bool done() const { return m_top && m_top->done; }

        void push(FLevel &level, uint32_t clientId, const envelope_t &frame, uint64_t generation)
        {
            level.parent = m_top;
            level.depth = depth() + 1U;
            level.clientId = clientId;
            level.id = frame.id;
            level.seq = frame.seq;
            level.generation = generation;
            m_top = &level;
        }

        void pop() { m_top = m_top->parent; }

        /** 仅当前连接在本层发出后到达的业务可以反向重入。 */
        bool accepts(uint32_t clientId, uint64_t generation) const
        {
            return !m_top || (!m_top->done && !m_top->replyOrder &&
                              m_top->clientId == clientId && generation >= m_top->generation);
        }

        FLevel *find(uint32_t clientId, uint64_t id, uint64_t seq) const
        {
            for (auto *level = m_top; level; level = level->parent)
            {
                if (level->clientId == clientId && level->id == id && level->seq == seq)
                {
                    return level;
                }
            }
            return nullptr;
        }

        /** 取消或断连只标记匹配层失败，外层仍等内层退出后才返回。 */
        bool cancel(uint32_t clientId, uint64_t id, uint64_t seq)
        {
            bool matched = false;
            for (auto *level = m_top; level; level = level->parent)
            {
                /** 已取消但尚未退栈的外层仍消费重复取消。 */
                if (!level->ok && level->clientId == clientId && (!id || level->id == id) &&
                    (!seq || level->seq == seq))
                {
                    level->done = true;
                    matched = true;
                }
            }
            return matched;
        }

    private:
        FLevel *m_top = nullptr;
    };
} // namespace rapidlink

#endif
