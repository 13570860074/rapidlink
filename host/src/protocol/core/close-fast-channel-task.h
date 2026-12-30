#ifndef FCLOSE_FAST_CHANNEL_TASK_H
#define FCLOSE_FAST_CHANNEL_TASK_H

#include "protocol/control.h"
#include "protocol/task.h"

namespace rapidlink
{

    class FCloseFastChannelTask : public FTask
    {
    public:
        static const uint32_t kFlag = control::kCloseFastChannel;

        uint32_t flag() const override
        {
            return kFlag;
        }
    };

} // namespace rapidlink

#endif
