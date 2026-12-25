#ifndef FQUERY_HOST_INFO_TASK_H
#define FQUERY_HOST_INFO_TASK_H

#include "task-manager/task.h"

namespace runtime
{

    /**
     * 查询宿主运行信息任务请求（0xFFFF0003）：
     * 标准空对象 JSON 请求 "{}"。
     */
    class FQueryHostInfoTask : public FTask
    {
    public:
        static const uint32_t kFlag = 0xFFFF0003U;

        uint32_t flag() const override
        {
            return kFlag;
        }

        bool read(const rapidjson::Value::ConstObject &obj) override
        {
            (void)obj;
            return true;
        }

        void write(rapidjson::Writer<rapidjson::StringBuffer> &writer) const override
        {
            (void)writer;
        }
    };

} // namespace runtime

#endif
