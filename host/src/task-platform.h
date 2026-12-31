#pragma once
#include "application/application.h"
#include "protocol/wire-limits.h"
#include "connect-manager/connect-manager.h"
#include "script-manager/script-manager.h"
#include "system-manager/system-manager.h"

// 两端分别编译 common/task。此文件在编译时选定 ID 范围、收发时机和主循环入口。
namespace rapidlink
{
    namespace task_platform
    {
        constexpr uint64_t firstId = 2;
        constexpr uint64_t maxTaskId = kMaxWireId;

        // Host 的接收回调允许同步反调。若有帧积压，调度器仍会按入站顺序排队。
        constexpr bool inlineReceive = true;
        inline bool willFlush()
        {
            return false;
        }
        inline void post(void (*fn)(void *), void *context)
        {
            pApplication->systemManager()->threadDispatchService()->post(fn, context);
        }
        inline bool control(uint32_t id, const envelope_t *frame)
        {
            return pApplication->scriptManager()->onRequest(id, frame);
        }
        inline bool sendParts(uint32_t id, const uint8_t *header, uint32_t len, const uint8_t *payload, uint32_t size)
        {
            return pApplication->connectManager()->sendBinaryParts(id, header, len, payload, size);
        }
        inline void collect()
        {
            pApplication->connectManager()->poll();
        }
        inline void beginWait()
        {
            pApplication->connectManager()->beginSyncWait();
        }
        inline void endWait()
        {
            pApplication->connectManager()->endSyncWait();
        }
        inline bool supportsWait()
        {
#ifdef __EMSCRIPTEN__
            return pApplication->connectManager()->supportsSyncWait();
#else
            return true;
#endif
        }
    } // namespace task_platform
} // namespace rapidlink
