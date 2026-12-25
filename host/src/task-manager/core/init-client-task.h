#ifndef FINIT_CLIENT_TASK_H
#define FINIT_CLIENT_TASK_H

#include "task-manager/task.h"
#include <string>

namespace runtime
{

    /**
     * 客户端初始化握手任务（0xFFFF0002）：
     * 客户端连入后发来的首帧标准 UTF-8 JSON 握手包（如 {"protocol":"rapidlink","version":1}）。
     */
    class FInitClientTask : public FTask
    {
    public:
        static const uint32_t kFlag = 0xFFFF0002U;

        std::string protocol = "rapidlink";
        uint32_t version = 1U;

        uint32_t flag() const override
        {
            return kFlag;
        }

        bool read(const rapidjson::Value::ConstObject &obj) override
        {
            if (obj.HasMember("protocol"))
            {
                if (!obj["protocol"].IsString())
                {
                    return false;
                }
                this->protocol.assign(obj["protocol"].GetString(), obj["protocol"].GetStringLength());
                if (this->protocol != "rapidlink")
                {
                    return false;
                }
            }
            else
            {
                this->protocol = "rapidlink";
            }

            if (obj.HasMember("version"))
            {
                if (!obj["version"].IsUint())
                {
                    return false;
                }
                this->version = obj["version"].GetUint();
            }
            else
            {
                this->version = 1U;
            }
            return true;
        }

        void write(rapidjson::Writer<rapidjson::StringBuffer> &writer) const override
        {
            writer.Key("protocol");
            writer.String(this->protocol.c_str(), static_cast<rapidjson::SizeType>(this->protocol.size()));
            writer.Key("version");
            writer.Uint(this->version);
        }
    };

} // namespace runtime

#endif
