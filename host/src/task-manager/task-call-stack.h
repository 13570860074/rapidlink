#ifndef FTASKCALLSTACK_H
#define FTASKCALLSTACK_H

#include "envelope.h"
#include "runtime-sdk.h"

namespace rapidlink
{
    /** 仅记录主线程的同步调用。每层由 sendSync 在栈上持有，退出顺序由 C++ 调用栈保证。 */
    class FTaskCallStack
    {
    public:
        /** 一次尚未返回的同步调用。回复定位、重入许可和返回顺序分别由不同字段决定。 */
        struct FLevel
        {
            /** 上一层等待，子调用返回后恢复。这里借用外层栈变量，不负责释放。 */
            FLevel *parent = nullptr;
            /** 本层请求发往的客户端。回复必须来自该连接。 */
            uint32_t clientId = 0U;
            /** 从 1 开始的实际阻塞深度，用于检查同步嵌套上限。 */
            uint32_t depth = 0U;
            /** 等待的任务、流或订阅 ID，同链子调用可以有不同的 ID。 */
            uint64_t id = 0ULL;
            /** 目标帧序号，防止同一流上其他帧的回复提前结束等待。 */
            uint64_t seq = 0ULL;
            /** 判定同步反调能否重入本层的调用链标识。 */
            uint64_t causalityId = 0ULL;
            /** 发出本层请求时的本地代次，早已入队的帧不能成为本层的回复。 */
            uint64_t generation = 0ULL;
            /** 提前回复在延期队列中的位置，隔离回复之后到达的业务。 */
            uint64_t replyOrder = 0ULL;
            /** 本层是否已结束等待。断连和取消也会置位。 */
            bool done = false;
            /** 表示成功取得回复。业务错误仍是有效回复，需另查 Error 位。 */
            bool ok = false;
            /** 调用者提供的输出位置，为空时仍等待回复，但不分配结果副本。 */
            runtime_envelope_t **outReply = nullptr;

            /** 结束本层等待，按需将业务头和载荷复制到同一块可由 runtime_free 释放的内存。 */
            void complete(const envelope_t &reply);
        };

        /** 只有栈顶可以直接结束当前等待循环。 */
        FLevel *top() const { return m_top; }
        uint32_t depth() const { return m_top ? m_top->depth : 0U; }
        bool active() const { return m_top != nullptr; }
        bool done() const { return m_top && m_top->done; }

        /** 调用方在发送前压栈，保证发送期间同步到达的回复也能找到对应层。 */
        void push(FLevel &level, uint32_t clientId, const envelope_t &frame, uint64_t generation)
        {
            level.parent = m_top;
            level.depth = depth() + 1U;
            level.clientId = clientId;
            level.id = frame.id;
            level.seq = frame.seq;
            level.causalityId = frame.causalityId;
            level.generation = generation;
            m_top = &level;
        }

        /** 仅在当前层退出时恢复父层，父层提前收到回复也不能越过子层返回。 */
        void pop() { m_top = m_top->parent; }

        /** 同步反调按当前调用链重入，单向消息等仍受当前连接限制。 */
        bool accepts(uint32_t clientId, uint64_t generation, const envelope_t &frame) const
        {
            if (!m_top)
            {
                return true;
            }
            if (m_top->done || m_top->replyOrder || generation < m_top->generation)
            {
                return false;
            }
            if (frame.ctrl & ENVELOPE_CTRL_SYNC)
            {
                // 同一条链可以经其他宿主和插件回到这里，最后一跳的连接可能已经改变。
                return frame.causalityId != 0ULL && frame.causalityId == m_top->causalityId;
            }
            return m_top->clientId == clientId;
        }

        /** 从内到外按连接、任务 ID 和帧序号匹配回复。调用链只决定能否重入。 */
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
