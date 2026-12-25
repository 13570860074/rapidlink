#ifndef FINIT_HOST_TASK_H
#define FINIT_HOST_TASK_H

#include "FHostRegistry.h"
#include "task-manager/task.h"
#include <string>
#include <vector>

namespace runtime
{

    /**
     * 宿主初始化握手任务（0xFFFF0001）：
     * 客户端连入时由宿主主动下发的宿主元数据载荷（与本地宿主表 JSON 字段严格统一）。
     */
    class FInitHostTask : public FTask
    {
    public:
        static const uint32_t kFlag = 0xFFFF0001U;

        int32_t hostPort = 0;
        uint32_t processId = 0U;
        uint32_t envelopeProtoVersion = 1U;
        std::string hostType;
        std::vector<uint8_t> hostData;

        uint32_t flag() const override
        {
            return kFlag;
        }

        bool read(const rapidjson::Value::ConstObject &obj) override
        {
            if (!obj.HasMember("hostPort") || !obj["hostPort"].IsInt())
            {
                return false;
            }

            this->hostPort = obj["hostPort"].GetInt();
            this->processId = (obj.HasMember("processId") && obj["processId"].IsUint())
                                  ? obj["processId"].GetUint()
                                  : 0U;
            this->envelopeProtoVersion = (obj.HasMember("envelopeProtoVersion") && obj["envelopeProtoVersion"].IsUint())
                                             ? obj["envelopeProtoVersion"].GetUint()
                                             : 1U;

            if (obj.HasMember("hostType") && obj["hostType"].IsString())
            {
                this->hostType.assign(obj["hostType"].GetString(), obj["hostType"].GetStringLength());
            }
            else
            {
                this->hostType.clear();
            }

            this->hostData.clear();
            if (obj.HasMember("hostData") && obj["hostData"].IsString())
            {
                const std::string rawData(obj["hostData"].GetString(), obj["hostData"].GetStringLength());
                const bool isBase64 =
                    obj.HasMember("hostDataEncoding") &&
                    obj["hostDataEncoding"].IsString() &&
                    std::string(obj["hostDataEncoding"].GetString(), obj["hostDataEncoding"].GetStringLength()) == "base64";
                if (isBase64)
                {
                    if (!rapidlink::detail::base64Decode(rawData, this->hostData))
                    {
                        return false;
                    }
                }
                else
                {
                    this->hostData.assign(
                        reinterpret_cast<const uint8_t *>(rawData.data()),
                        reinterpret_cast<const uint8_t *>(rawData.data()) + rawData.size());
                }
                if (this->hostData.size() > kMaxHostDataBytes)
                {
                    return false;
                }
            }
            return true;
        }

        void write(rapidjson::Writer<rapidjson::StringBuffer> &writer) const override
        {
            writer.Key("hostPort");
            writer.Int(this->hostPort);
            writer.Key("processId");
            writer.Uint(this->processId);
            writer.Key("envelopeProtoVersion");
            writer.Uint(this->envelopeProtoVersion);
            writer.Key("hostType");
            writer.String(this->hostType.c_str(), static_cast<rapidjson::SizeType>(this->hostType.size()));

            if (!this->hostData.empty() && this->hostData.size() <= kMaxHostDataBytes)
            {
                if (rapidlink::detail::isValidPrintableUtf8(this->hostData))
                {
                    writer.Key("hostData");
                    writer.String(
                        reinterpret_cast<const char *>(this->hostData.data()),
                        static_cast<rapidjson::SizeType>(this->hostData.size()));
                    writer.Key("hostDataEncoding");
                    writer.String("utf8");
                }
                else
                {
                    const std::string b64 = rapidlink::detail::base64Encode(
                        this->hostData.data(),
                        this->hostData.size());
                    writer.Key("hostData");
                    writer.String(b64.c_str(), static_cast<rapidjson::SizeType>(b64.size()));
                    writer.Key("hostDataEncoding");
                    writer.String("base64");
                }
            }
        }
    };

} // namespace runtime

#endif
