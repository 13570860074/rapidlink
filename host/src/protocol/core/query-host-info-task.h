#ifndef FQUERY_HOST_INFO_TASK_H
#define FQUERY_HOST_INFO_TASK_H

#include "protocol/control.h"
#include "protocol/task.h"

namespace rapidlink
{

    /**
     * 查询宿主运行信息任务请求（0xFFFF0003）：
     * 标准空对象 JSON 请求 "{}"。
     */
    class FQueryHostInfoTask : public FTask
    {
    public:
        static const uint32_t kFlag = control::kQueryHostInfo;

        uint32_t flag() const override
        {
            return kFlag;
        }
    };

} // namespace rapidlink

#endif
