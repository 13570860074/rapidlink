#ifndef FCLOSE_FAST_CHANNEL_TASK_H
#define FCLOSE_FAST_CHANNEL_TASK_H

#include "task-manager/task.h"

namespace runtime
{

    class FCloseFastChannelTask : public FTask
    {
    public:
        static const uint32_t kFlag = 0xFFFF0006U;

        uint32_t flag() const override
        {
            return kFlag;
        }
    };

} // namespace runtime

#endif
