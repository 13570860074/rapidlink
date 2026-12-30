#ifndef FINIT_CLIENT_TASK_H
#define FINIT_CLIENT_TASK_H

#include "protocol/control.h"
#include "protocol/handshake.h"
#include "protocol/metadata-json.h"
#include "protocol/task.h"
#include <vector>

namespace rapidlink
{

    /**
     * 客户端初始化握手任务（0xFFFF0002）：
     * 客户端连入后发来的首帧标准 UTF-8 JSON 握手包（支持可选 processId / metadata）。
     */
    class FInitClientTask : public FTask
    {
    public:
        static const uint32_t kFlag = control::kInitClient;

        uint32_t processId = 0U;
        bool syncFlag = false;
        std::vector<uint8_t> metadata;

        uint32_t flag() const override
        {
            return kFlag;
        }

        bool read(const rapidjson::Value::ConstObject &obj) override
        {
            const auto protocol = obj.FindMember("protocol");
            const auto version = obj.FindMember("version");
            if (protocol == obj.MemberEnd() || protocol->value != handshake::kProtocol ||
                version == obj.MemberEnd() || !version->value.IsUint() || version->value.GetUint() != handshake::kVersion)
            {
                return false;
            }

            this->syncFlag = handshake::supportsSyncFlag(obj);
            if (obj.HasMember("processId"))
            {
                if (!obj["processId"].IsUint())
                {
                    return false;
                }
                this->processId = obj["processId"].GetUint();
            }
            else
            {
                this->processId = 0U;
            }

            /** 客户端未提供 metadata 时忽略独立的编码提示。 */
            this->metadata.clear();
            return !obj.HasMember("metadata") || FMetadataJson::read(obj, this->metadata);
        }
    };

} // namespace rapidlink

#endif
