#ifndef FINIT_CLIENT_TASK_H
#define FINIT_CLIENT_TASK_H

#include "task-manager/task.h"

namespace runtime
{

/**
 * 客户端初始化握手任务（0xFFFF0002）：
 * 校验客户端连入后发来的首帧标准 UTF-8 JSON 握手包（如 {"protocol":"rapidlink","version":1}）。
 */
class FInitClientTask : public FTask
{
public:
    static const uint32_t kFlag = 0xFFFF0002U;

    uint32_t flag() const override
    {
        return kFlag;
    }

    void implement(uint32_t /*clientId*/, envelope_t * /*envelope*/) override
    {
    }

    static inline std::vector<uint8_t> encode()
    {
        rapidjson::Document doc;
        doc.SetObject();
        rapidjson::Document::AllocatorType &alloc = doc.GetAllocator();
        doc.AddMember("protocol", std::string("rapidlink"), alloc);
        doc.AddMember("version", 1U, alloc);
        return stringifyJson(doc);
    }

    static inline bool decode(const uint8_t *data, uint32_t len)
    {
        rapidjson::Document doc;
        if (!parseJsonObject(data, len, doc, false))
        {
            return false;
        }
        if (doc.HasMember("protocol"))
        {
            if (!doc["protocol"].IsString())
            {
                return false;
            }
            const std::string proto(doc["protocol"].GetString(), doc["protocol"].GetStringLength());
            if (proto != "rapidlink")
            {
                return false;
            }
        }
        return true;
    }

    static inline bool verify(const envelope_t &envelope)
    {
        return envelope.flag == kFlag && decode(envelope.payload, envelope.payloadLen);
    }
};

} // namespace runtime

#endif
