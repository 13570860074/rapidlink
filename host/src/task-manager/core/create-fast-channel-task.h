#ifndef FCREATE_FAST_CHANNEL_TASK_H
#define FCREATE_FAST_CHANNEL_TASK_H

#include "task-manager/task.h"

namespace runtime
{
    class FCreateFastChannelTask : public FTask
    {
    public:
        static const uint32_t kFlag = 0xFFFF0005U;

        uint32_t flag() const override
        {
            return kFlag;
        }
    };

}

#endif
