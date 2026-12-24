#ifndef FQUERY_HOST_INFO_TASK_H
#define FQUERY_HOST_INFO_TASK_H

#include "task-manager/core/init-host-task.h"

namespace runtime
{

/**
 * 查询宿主运行信息任务（0xFFFF0003）：
 * 接收标准 JSON 请求（"{}"）并以标准 JSON 返回当前宿主的端口、PID、hostType、domain 与动态 hostData。
 */
class FQueryHostInfoTask : public FTask
{
public:
    static const uint32_t kFlag = 0xFFFF0003U;

    uint32_t flag() const override
    {
        return kFlag;
    }

    void implement(uint32_t clientId, envelope_t *envelope) override
    {
        if (envelope == NULL || envelope->type != ENVELOPE_MESSAGE_REQUEST)
        {
            return;
        }
        rapidjson::Document reqDoc;
        if (!parseJsonObject(envelope->payload, envelope->payloadLen, reqDoc, true))
        {
            return;
        }
        const int32_t boundPort =
            (pApplication != NULL && pApplication->connectManager() != NULL &&
             pApplication->connectManager()->hostConnectService() != NULL)
                ? pApplication->connectManager()->hostConnectService()->port()
                : 0;

        const FInitHostTask::FData info = FInitHostTask::captureCurrent(boundPort, runtime_envelope_version());
        std::vector<uint8_t> replyBytes;
        if (FInitHostTask::encode(info, replyBytes))
        {
            sendReply(clientId, envelope->id, replyBytes);
        }
    }
};

} // namespace runtime

#endif
