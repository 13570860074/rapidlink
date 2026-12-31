#ifndef FQUERY_HOST_INFO_REPLY_H
#define FQUERY_HOST_INFO_REPLY_H

#include "protocol/host-info-json.h"
#include "protocol/task.h"

namespace rapidlink
{

    /**
     * 查询宿主运行信息任务回复（对应 0xFFFF0003）：
     * 返回当前宿主的端口、PID、协议版本、hostType 与动态 metadata。
     */
    class FQueryHostInfoReply : public FReply
    {
      public:
        HostRecord host;

        void write(rapidjson::Writer<rapidjson::StringBuffer> &writer) const override
        {
            writeHostInfoFields(writer, this->host);
        }
    };

} // namespace rapidlink

#endif
