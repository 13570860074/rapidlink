#ifndef CLIENT_INIT_HOST_TASK_H
#define CLIENT_INIT_HOST_TASK_H

#include "protocol/control.h"
#include "protocol/handshake.h"
#include "protocol/metadata-json.h"
#include "protocol/host-app-info.h"
#include "protocol/task.h"
#include <string>

/**
 * 宿主初始化握手任务（0xFFFF0001）：
 * 解析宿主连入后主动下发的首帧标准 UTF-8 JSON 宿主信息。
 */
class InitHostTask
{
  public:
    static constexpr uint32_t kFlag = rapidlink::control::kInitHost;

    static inline bool decodePayload(const uint8_t *data, uint32_t len, uint32_t envelopeVersion, HostAppInfo &out)
    {
        rapidjson::Document doc;
        if (!Task::parseJsonObject(data, len, doc) || !doc.HasMember("hostPort") || !doc["hostPort"].IsInt())
        {
            return false;
        }

        const rapidjson::Value &root = doc;
        out = HostAppInfo{};
        out.envelopeProtoVersion = envelopeVersion;
        out.syncFlag = rapidlink::handshake::supportsSyncFlag(root.GetObject());
        out.hostPort = doc["hostPort"].GetInt();
        if (doc.HasMember("processId") && doc["processId"].IsUint())
        {
            out.processId = doc["processId"].GetUint();
        }
        if (doc.HasMember("hostType") && doc["hostType"].IsString())
        {
            out.hostType.assign(doc["hostType"].GetString(), doc["hostType"].GetStringLength());
        }

        // 保留旧宿主握手的容错行为，非字符串的可选字段视为缺省。
        if (!doc.HasMember("metadata") || !doc["metadata"].IsString())
        {
            return true;
        }
        const bool base64 = doc.HasMember("metadataEncoding") && doc["metadataEncoding"] == "base64";
        return rapidlink::FMetadataJson::decode(doc["metadata"], base64, out.metadata);
    }

    static inline bool decodeEnvelope(const envelope_t &envelope, HostAppInfo &out)
    {
        if (envelope.flag != kFlag)
        {
            return false;
        }
        return decodePayload(envelope.payload, envelope.payloadLen, envelope.version, out);
    }
};

#endif
