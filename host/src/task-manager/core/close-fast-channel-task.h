#ifndef FCLOSE_FAST_CHANNEL_TASK_H
#define FCLOSE_FAST_CHANNEL_TASK_H

#include "task-manager/task.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"

namespace runtime
{

/**
 * 关闭每连接独占 64MB Fast Track 共享内存加速通道任务（0xFFFF0006）。
 */
class FCloseFastChannelTask : public FTask
{
public:
    static const uint32_t kFlag = 0xFFFF0006U;

    uint32_t flag() const override
    {
        return kFlag;
    }

    void implement(uint32_t clientId, envelope_t *envelope) override
    {
        if (envelope != NULL && envelope->payloadLen > 0U)
        {
            rapidjson::Document reqDoc;
            if (!parseJsonObject(envelope->payload, envelope->payloadLen, reqDoc, true))
            {
                return;
            }
        }
        if (pApplication != NULL && pApplication->connectManager() != NULL &&
            pApplication->connectManager()->hostConnectService() != NULL)
        {
            pApplication->connectManager()->hostConnectService()->closeFastChannel(clientId);
        }
    }
};

} // namespace runtime

#endif
