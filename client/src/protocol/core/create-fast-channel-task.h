#ifndef CLIENT_CREATE_FAST_CHANNEL_TASK_H
#define CLIENT_CREATE_FAST_CHANNEL_TASK_H

#include "protocol/control.h"
#include "protocol/task.h"
#include <string>

/**
 * 创建每连接独占 Fast Track 共享内存加速通道任务（0xFFFF0005）：
 * 发送标准 JSON 请求 "{}"。客户端归还带通知标记的回复槽时唤醒宿主。
 */
class CreateFastChannelTask
{
  public:
    static constexpr uint32_t kFlag = rapidlink::control::kCreateFastChannel;

    static inline std::vector<uint8_t> buildEnvelope(uint32_t envelopeVersion, uint64_t id)
    {
        const auto payload = Task::encodeEmptyObject();
        return Task::encodeEnvelopePacket(envelopeVersion, id, ENVELOPE_MESSAGE_REQUEST, ENVELOPE_CTRL_EXPECT_REPLY,
                                          kFlag, payload.data(), static_cast<uint32_t>(payload.size()));
    }

    static inline bool decodeReply(const envelope_t &envelope, std::string &outChannelName)
    {
        outChannelName.clear();
        if (envelope.type != ENVELOPE_MESSAGE_RESPONSE)
        {
            return false;
        }
        rapidjson::Document doc;
        if (!Task::parseJsonObject(envelope.payload, envelope.payloadLen, doc) || !doc.HasMember("stateCode") ||
            !doc["stateCode"].IsInt() || doc["stateCode"].GetInt() != 0 || !doc.HasMember("channelName") ||
            !doc["channelName"].IsString())
        {
            return false;
        }
        outChannelName.assign(doc["channelName"].GetString(), doc["channelName"].GetStringLength());
        return !outChannelName.empty();
    }
};

#endif
