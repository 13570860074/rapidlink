#ifndef FINIT_HOST_TASK_H
#define FINIT_HOST_TASK_H

#include "task-manager/task.h"
#include "host-manager/host-manager.h"
#include "application/application.h"
#include "connect-manager/host-connect-service.h"
#include "FHostRegistry.h"
#include "FSystem.h"
#include <string>
#include <vector>

namespace runtime
{

/**
 * 宿主初始化握手任务（0xFFFF0001）：
 * 客户端连入时由宿主主动下发标准 UTF-8 JSON 对象（与本地宿主表 JSON 字段严格统一）。
 */
class FInitHostTask : public FTask
{
public:
    static const uint32_t kFlag = 0xFFFF0001U;

    struct FData
    {
        int32_t hostPort = 0;
        uint32_t processId = 0U;
        uint32_t envelopeProtoVersion = 1U;
        std::string hostType;
        std::string domain = "default";
        std::vector<uint8_t> hostData;
    };

    uint32_t flag() const override
    {
        return kFlag;
    }

    void implement(uint32_t /*clientId*/, envelope_t * /*envelope*/) override
    {
    }

    /** 采集当前宿主运行时快照 */
    static inline FData captureCurrent(int32_t port, uint32_t envelopeVersion)
    {
        FData info;
        info.hostPort = port;
        info.processId = FSystem::GetCurrentProcessId();
        info.envelopeProtoVersion = envelopeVersion;
        if (pApplication != NULL && pApplication->hostManager() != NULL)
        {
            info.hostType = pApplication->hostManager()->hostType();
            info.domain = rapidlink::normalizeDomain(pApplication->hostManager()->domain());
            info.hostData = pApplication->hostManager()->hostData();
        }
        return info;
    }

    /** 编码为标准 UTF-8 JSON 对象 */
    static inline bool encode(const FData &info, std::vector<uint8_t> &out)
    {
        if (info.hostData.size() > kMaxHostDataBytes)
        {
            return false;
        }
        rapidjson::Document doc;
        doc.SetObject();
        rapidjson::Document::AllocatorType &alloc = doc.GetAllocator();

        const std::string normDomain = rapidlink::normalizeDomain(info.domain);
        doc.AddMember("hostPort", info.hostPort, alloc);
        doc.AddMember("processId", info.processId, alloc);
        doc.AddMember("envelopeProtoVersion", info.envelopeProtoVersion, alloc);
        doc.AddMember("hostType", info.hostType, alloc);
        doc.AddMember("domain", normDomain, alloc);

        if (!info.hostData.empty())
        {
            if (rapidlink::detail::isValidPrintableUtf8(info.hostData))
            {
                const std::string utf8Str(
                    reinterpret_cast<const char *>(info.hostData.data()),
                    info.hostData.size());
                doc.AddMember("hostData", utf8Str, alloc);
                doc.AddMember("hostDataEncoding", std::string("utf8"), alloc);
            }
            else
            {
                const std::string b64 = rapidlink::detail::base64Encode(
                    info.hostData.data(),
                    info.hostData.size());
                doc.AddMember("hostData", b64, alloc);
                doc.AddMember("hostDataEncoding", std::string("base64"), alloc);
            }
        }

        out = stringifyJson(doc);
        return !out.empty();
    }

    /** 解码标准 UTF-8 JSON 宿主信息载荷 */
    static inline bool decode(const uint8_t *data, uint32_t len, FData &out)
    {
        rapidjson::Document doc;
        if (!parseJsonObject(data, len, doc, false) ||
            !doc.HasMember("hostPort") ||
            !doc["hostPort"].IsInt())
        {
            return false;
        }

        out = FData{};
        out.hostPort = doc["hostPort"].GetInt();
        if (doc.HasMember("processId") && doc["processId"].IsUint())
        {
            out.processId = doc["processId"].GetUint();
        }
        if (doc.HasMember("envelopeProtoVersion") && doc["envelopeProtoVersion"].IsUint())
        {
            out.envelopeProtoVersion = doc["envelopeProtoVersion"].GetUint();
        }
        if (doc.HasMember("hostType") && doc["hostType"].IsString())
        {
            out.hostType.assign(doc["hostType"].GetString(), doc["hostType"].GetStringLength());
        }
        if (doc.HasMember("domain") && doc["domain"].IsString())
        {
            out.domain = rapidlink::normalizeDomain(
                std::string(doc["domain"].GetString(), doc["domain"].GetStringLength()));
        }
        if (doc.HasMember("hostData") && doc["hostData"].IsString())
        {
            const std::string rawData(doc["hostData"].GetString(), doc["hostData"].GetStringLength());
            const bool isBase64 =
                doc.HasMember("hostDataEncoding") &&
                doc["hostDataEncoding"].IsString() &&
                std::string(doc["hostDataEncoding"].GetString(), doc["hostDataEncoding"].GetStringLength()) == "base64";
            if (isBase64)
            {
                if (!rapidlink::detail::base64Decode(rawData, out.hostData))
                {
                    return false;
                }
            }
            else
            {
                out.hostData.assign(
                    reinterpret_cast<const uint8_t *>(rawData.data()),
                    reinterpret_cast<const uint8_t *>(rawData.data()) + rawData.size());
            }
            if (out.hostData.size() > kMaxHostDataBytes)
            {
                return false;
            }
        }
        return true;
    }

    /** 直接向指定客户端下发宿主初始化握手信封（id == 0，标准 JSON 载荷） */
    static inline bool send(FHostConnectService *service, uint32_t clientId, uint32_t envelopeVersion)
    {
        if (service == NULL || pApplication == NULL || pApplication->hostManager() == NULL)
        {
            return false;
        }
        const FData info = captureCurrent(service->port(), envelopeVersion);
        std::vector<uint8_t> payload;
        if (!encode(info, payload))
        {
            return false;
        }
        envelope_t envelope = {};
        envelope.version = envelopeVersion;
        envelope.type = ENVELOPE_MESSAGE_REQUEST;
        envelope.flag = kFlag;
        envelope.payloadLen = static_cast<uint32_t>(payload.size());
        envelope.payload = payload.empty() ? NULL : payload.data();

        uint8_t header[64];
        const uint32_t headerSize = envelope_encode_header(&envelope, header, sizeof(header));
        return headerSize != 0U &&
               service->sendBinaryParts(
                   clientId,
                   header,
                   headerSize,
                   payload.empty() ? NULL : payload.data(),
                   static_cast<uint32_t>(payload.size()));
    }
};

} // namespace runtime

#endif
