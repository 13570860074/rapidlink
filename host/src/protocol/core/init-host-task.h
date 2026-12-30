#ifndef FINIT_HOST_TASK_H
#define FINIT_HOST_TASK_H

#include "protocol/control.h"
#include "protocol/handshake.h"
#include "protocol/host-info-json.h"
#include "protocol/task.h"

namespace rapidlink
{

    /**
     * 宿主初始化握手任务（0xFFFF0001）：
     * 客户端连入时由宿主主动下发的宿主元数据载荷（与本地宿主表 JSON 字段严格统一）。
     */
    class FInitHostTask : public FTask
    {
    public:
        static const uint32_t kFlag = control::kInitHost;

        HostRecord host;
        uint32_t clientId = 0U;

        uint32_t flag() const override
        {
            return kFlag;
        }

        void write(rapidjson::Writer<rapidjson::StringBuffer> &writer) const override
        {
            writeHostInfoFields(writer, this->host, this->clientId);
            handshake::writeSyncFlag(writer);
        }
    };

} // namespace rapidlink

#endif
