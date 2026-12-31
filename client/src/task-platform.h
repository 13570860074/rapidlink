#pragma once
#include "application/application.h"
#include "protocol/wire-limits.h"
#include "connect-manager/connect-manager.h"
#include "system-manager/system-manager.h"

// 两端分别编译 common/task。此文件在编译时选定 ID 范围、收发时机和主循环入口。
namespace rapidlink
{
    namespace task_platform
    {
        constexpr uint64_t firstId = 1;
        constexpr uint64_t maxTaskId = kMaxClientTaskId;

        // 客户端的接收槽必须在进入可重入的业务回调前归还。
        constexpr bool inlineReceive = false;
        inline bool willFlush()
        {
            return Application::instance()->connectManager()->isFastChannelDispatching();
        }
        inline void post(void (*fn)(void *), void *context)
        {
            Application::instance()->systemManager()->threadDispatchService()->post(fn, context);
        }
        // Client 已在握手层消费控制任务，进入调度器的请求交给业务监听器。
        inline bool control(uint32_t, const envelope_t *)
        {
            return false;
        }
        inline bool sendParts(uint32_t id, const uint8_t *header, uint32_t len, const uint8_t *payload, uint32_t size)
        {
            return Application::instance()->connectManager()->sendBinary(id, header, len, payload, size);
        }
        inline void collect()
        {
            Application::instance()->connectManager()->poll();
        }
        inline void beginWait()
        {
            Application::instance()->connectManager()->beginSyncWait();
        }
        inline void endWait()
        {
            Application::instance()->connectManager()->endSyncWait();
        }
        inline bool supportsWait()
        {
            return true;
        }
    } // namespace task_platform
} // namespace rapidlink
