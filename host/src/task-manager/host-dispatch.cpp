#include "task/task-manager.h"
#include "task-platform.h"
#include "event-manager/event-manager.h"
#include "task/spin-pause.h"
#include <chrono>

namespace rapidlink
{
    void FTaskManager::attachTransport()
    {
        pApplication->eventManager()->on(EEventType::kConnect_Open,
                                         reinterpret_cast<void *>(&FTaskManager::onConnectOpenEvent), this);
        pApplication->eventManager()->on(EEventType::kConnect_Close,
                                         reinterpret_cast<void *>(&FTaskManager::onConnectCloseEvent), this);
        pApplication->eventManager()->on(EEventType::kConnect_RecvMsg,
                                         reinterpret_cast<void *>(&FTaskManager::onConnectRecvMsgEvent), this);
    }

    /** 每次有活动后先自旋 500 微秒。空闲时挂起等待，避免长时间占用主线程所在的核心。 */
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
            const bool hadQueuedWork = this->hasPendingInbound();
            if (hadQueuedWork)
            {
                this->drainQueues();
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
                this->m_syncWakeCv.wait_for(lock, std::chrono::milliseconds(2), [&]() {
                    return ctx.done || this->m_stopping ||
                           this->m_syncWakeEpoch.load(std::memory_order_acquire) != wakeEpochBefore;
                });
            }
            // 恢复主动轮询后才允许业务重入，子层独立管理自己的休眠。
            connections->setSyncSleeping(false);
#endif
        }

        return ctx.ok;
    }

} // namespace rapidlink
