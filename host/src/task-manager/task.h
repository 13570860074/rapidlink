#ifndef FTASK_H
#define FTASK_H

#ifndef RAPIDJSON_HAS_STDSTRING
#define RAPIDJSON_HAS_STDSTRING 1
#endif

#include "envelope.h"
#include "runtime-sdk.h"
#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace runtime
{

    /**
     * 宿主侧内部控制任务基类：
     * 每个核心协议任务（握手、宿主信息查询、64MB 共享内存通道创建/关闭）独立声明为一个派生类，
     * 统一使用高保留段 flag（0xFFFF0000+）与标准 UTF-8 JSON 载荷。
     */
    class FTask
    {
    public:
        static const uint32_t kMaxHostDataBytes = 256U * 1024U;

        virtual ~FTask() {}

        /** 返回当前任务绑定的控制帧 flag */
        virtual uint32_t flag() const = 0;

        /** 执行客户端发来的控制请求 */
        virtual void implement(uint32_t clientId, envelope_t *envelope) = 0;

        /** 构造最小标准 JSON 空对象 "{}" 字节流 */
        static inline std::vector<uint8_t> encodeEmptyObject()
        {
            std::vector<uint8_t> out(2U);
            out[0] = static_cast<uint8_t>('{');
            out[1] = static_cast<uint8_t>('}');
            return out;
        }

        /** 将 RapidJSON Document 序列化为紧凑 UTF-8 JSON 字节流 */
        static inline std::vector<uint8_t> stringifyJson(const rapidjson::Document &doc)
        {
            rapidjson::StringBuffer buffer;
            rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
            doc.Accept(writer);
            const char *str = buffer.GetString();
            const size_t size = buffer.GetSize();
            return std::vector<uint8_t>(
                reinterpret_cast<const uint8_t *>(str),
                reinterpret_cast<const uint8_t *>(str) + size);
        }

        /** 解析并校验 UTF-8 标准 JSON 对象载荷（allowEmpty=true 时允许 0 字节视为空对象） */
        static inline bool parseJsonObject(const uint8_t *data, uint32_t len, rapidjson::Document &outDoc, bool allowEmpty = false)
        {
            if (len == 0U)
            {
                if (!allowEmpty)
                {
                    return false;
                }
                outDoc.SetObject();
                return true;
            }
            if (data == NULL)
            {
                return false;
            }
            outDoc.Parse(reinterpret_cast<const char *>(data), static_cast<size_t>(len));
            return !outDoc.HasParseError() && outDoc.IsObject();
        }

        /** 向指定客户端发送控制任务标准 JSON RESPONSE 回复 */
        static inline bool sendReply(uint32_t clientId, uint64_t taskId, const std::vector<uint8_t> &payload)
        {
            runtime_reply_options_t options = {};
            options.clientId = clientId;
            options.taskId = taskId;
            options.payloadLen = static_cast<uint32_t>(payload.size());
            options.payload = payload.empty() ? NULL : payload.data();
            return runtime_reply(&options) == RUNTIME_SDK_TRUE;
        }
    };

} // namespace runtime

#endif
