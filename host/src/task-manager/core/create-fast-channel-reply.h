#ifndef FCREATE_FAST_CHANNEL_REPLY_H
#define FCREATE_FAST_CHANNEL_REPLY_H

#include "task-manager/task.h"
#include <string>

namespace runtime
{

    class FCreateFastChannelReply : public FReply
    {
    public:
        int32_t stateCode = -1;
        std::string channelName;

        bool read(const rapidjson::Value::ConstObject &obj) override
        {
            if (!obj.HasMember("stateCode") || !obj["stateCode"].IsInt())
            {
                return false;
            }
            this->stateCode = obj["stateCode"].GetInt();
            if (obj.HasMember("channelName") && obj["channelName"].IsString())
            {
                this->channelName.assign(obj["channelName"].GetString(), obj["channelName"].GetStringLength());
            }
            else
            {
                this->channelName.clear();
            }
            return true;
        }

        void write(rapidjson::Writer<rapidjson::StringBuffer> &writer) const override
        {
            writer.Key("stateCode");
            writer.Int(this->stateCode);
            writer.Key("channelName");
            writer.String(this->channelName.c_str(), static_cast<rapidjson::SizeType>(this->channelName.size()));
        }
    };

} // namespace runtime

#endif
