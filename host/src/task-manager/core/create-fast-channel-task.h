#ifndef FCREATE_FAST_CHANNEL_TASK_H
#define FCREATE_FAST_CHANNEL_TASK_H

#include "task-manager/task.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"
#include <string>
#include <vector>

namespace runtime
{

/**
 * 创建每连接独占 64MB Fast Track 共享内存加速通道任务（0xFFFF0005）：
 * 接收标准 JSON 请求（"{}"），准备本机共享内存服务端并返回标准 JSON：
 * {"stateCode": 0, "channelName": "..."}。
 */
class FCreateFastChannelTask : public FTask
{
public:
    static const uint32_t kFlag = 0xFFFF0005U;

    struct FReply
    {
        int32_t stateCode = -1;
        std::string channelName;
    };

    uint32_t flag() const override
    {
        return kFlag;
    }

    static inline bool encodeReply(const FReply &reply, std::vector<uint8_t> &out)
    {
        rapidjson::Document doc;
        doc.SetObject();
        rapidjson::Document::AllocatorType &alloc = doc.GetAllocator();
        doc.AddMember("stateCode", reply.stateCode, alloc);
        doc.AddMember("channelName", reply.channelName, alloc);
        out = stringifyJson(doc);
        return !out.empty();
    }

    static inline bool decodeReply(const uint8_t *data, uint32_t len, FReply &out)
    {
        out = FReply{};
        rapidjson::Document doc;
        if (!parseJsonObject(data, len, doc, false) ||
            !doc.HasMember("stateCode") ||
            !doc["stateCode"].IsInt())
        {
            return false;
        }
        out.stateCode = doc["stateCode"].GetInt();
        if (doc.HasMember("channelName") && doc["channelName"].IsString())
        {
            out.channelName.assign(doc["channelName"].GetString(), doc["channelName"].GetStringLength());
        }
        return true;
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
        if (pApplication == NULL || pApplication->connectManager() == NULL ||
            pApplication->connectManager()->hostConnectService() == NULL)
        {
            return;
        }

        FHostConnectService *connectService = pApplication->connectManager()->hostConnectService();
        std::string channelName;
        const bool created = connectService->createFastChannel(clientId, envelope->version, channelName);

        FReply reply;
        reply.stateCode = created ? 0 : -1;
        if (created)
        {
            reply.channelName = channelName;
        }

        std::vector<uint8_t> replyBytes;
        bool replied = false;
        if (encodeReply(reply, replyBytes))
        {
            replied = sendReply(clientId, envelope->id, replyBytes);
        }

        bool activated = false;
        if (replied && created)
        {
            activated = connectService->activateFastChannel(clientId);
        }
        if (created && !activated)
        {
            connectService->closeFastChannel(clientId);
        }
    }
};

} // namespace runtime

#endif
