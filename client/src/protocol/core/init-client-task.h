#ifndef CLIENT_INIT_CLIENT_TASK_H
#define CLIENT_INIT_CLIENT_TASK_H

#include "protocol/control.h"
#include "protocol/handshake.h"
#include "protocol/metadata-json.h"
#include "protocol/task.h"
#include <vector>

/**
 * 客户端初始化握手任务（0xFFFF0002）：
 * 连接建立后向宿主发送首帧标准 UTF-8 JSON 客户端握手信封（id == 0），支持可选 processId / metadata。
 */
class InitClientTask
{
  public:
    static constexpr uint32_t kFlag = rapidlink::control::kInitClient;

    static inline std::vector<uint8_t> encodePayload(uint32_t processId, const std::vector<uint8_t> &metadata)
    {
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        writer.StartObject();
        writer.Key("protocol");
        writer.String(rapidlink::handshake::kProtocol);
        writer.Key("version");
        writer.Uint(rapidlink::handshake::kVersion);
        rapidlink::handshake::writeSyncFlag(writer);
        if (processId > 0U)
        {
            writer.Key("processId");
            writer.Uint(processId);
        }
        if (metadata.size() <= rapidlink::kMaxMetadataSize)
        {
            rapidlink::FMetadataJson::write(writer, metadata);
        }
        writer.EndObject();
        const auto *bytes = reinterpret_cast<const uint8_t *>(buffer.GetString());
        return std::vector<uint8_t>(bytes, bytes + buffer.GetSize());
    }

    static inline std::vector<uint8_t> buildEnvelopeFromPayload(uint32_t envelopeVersion,
                                                                const std::vector<uint8_t> &payload)
    {
        return Task::encodeEnvelopePacket(envelopeVersion, 0ULL, ENVELOPE_MESSAGE_REQUEST, ENVELOPE_CTRL_NONE, kFlag,
                                          payload.empty() ? nullptr : payload.data(),
                                          static_cast<uint32_t>(payload.size()));
    }
};

#endif
