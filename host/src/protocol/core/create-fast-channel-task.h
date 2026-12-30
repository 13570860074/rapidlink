#ifndef FCREATE_FAST_CHANNEL_TASK_H
#define FCREATE_FAST_CHANNEL_TASK_H

#include "protocol/control.h"
#include "protocol/task.h"

namespace rapidlink
{
    class FCreateFastChannelTask : public FTask
    {
    public:
        static const uint32_t kFlag = control::kCreateFastChannel;

        uint32_t flag() const override
        {
            return kFlag;
        }
    };

}

#endif
