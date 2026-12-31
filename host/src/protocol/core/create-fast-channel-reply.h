#ifndef FCREATE_FAST_CHANNEL_REPLY_H
#define FCREATE_FAST_CHANNEL_REPLY_H

#include "protocol/task.h"
#include <string>

namespace rapidlink
{

    class FCreateFastChannelReply : public FReply
    {
      public:
        int32_t stateCode = -1;
        std::string channelName;

        void write(rapidjson::Writer<rapidjson::StringBuffer> &writer) const override
        {
            writer.Key("stateCode");
            writer.Int(this->stateCode);
            writer.Key("channelName");
            writer.String(this->channelName.c_str(), static_cast<rapidjson::SizeType>(this->channelName.size()));
        }
    };

} // namespace rapidlink

#endif
