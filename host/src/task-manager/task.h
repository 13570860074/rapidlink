#ifndef FTASK_H
#define FTASK_H

#ifndef RAPIDJSON_HAS_STDSTRING
#define RAPIDJSON_HAS_STDSTRING 1
#endif

#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"
#include <cstddef>
#include <cstdint>
#include <string>

namespace runtime
{

    /**
     * 宿主侧内部控制任务数据与编解码基类：
     * 派生类通过重写 read / write 完成标准 UTF-8 JSON 字段读写，不包含业务状态或消息发送行为。
     */
    class FTask
    {
    public:
        static const uint32_t kMaxHostDataBytes = 256U * 1024U;

        virtual ~FTask() = default;

        /** 返回当前任务绑定的控制帧 flag */
        virtual uint32_t flag() const = 0;

        /** 从 JSON 对象读取字段（校验失败返回 false） */
        virtual bool read(const rapidjson::Value::ConstObject &obj)
        {
            (void)obj;
            return true;
        }

        /** 向 JSON Writer 写入字段 */
        virtual void write(rapidjson::Writer<rapidjson::StringBuffer> &writer) const
        {
            (void)writer;
        }

        /** 解析字节缓冲区（allowEmpty=true 时允许 0 字节视为空 JSON 对象） */
        bool parse(const uint8_t *data, uint32_t len, bool allowEmpty = false)
        {
            rapidjson::Document doc;
            if (len == 0U)
            {
                if (!allowEmpty)
                {
                    return false;
                }
                doc.SetObject();
            }
            else
            {
                if (data == NULL)
                {
                    return false;
                }
                doc.Parse(reinterpret_cast<const char *>(data), static_cast<size_t>(len));
                if (doc.HasParseError() || !doc.IsObject())
                {
                    return false;
                }
            }
            const rapidjson::Value &root = doc;
            return this->read(root.GetObject());
        }

        /** 解析 UTF-8 JSON 字符串 */
        bool parse(const std::string &data, bool allowEmpty = false)
        {
            return this->parse(
                data.empty() ? NULL : reinterpret_cast<const uint8_t *>(data.data()),
                static_cast<uint32_t>(data.size()),
                allowEmpty);
        }

        /** 序列化为紧凑 UTF-8 JSON 字符串 */
        std::string stringify() const
        {
            rapidjson::StringBuffer buffer;
            rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
            writer.StartObject();
            this->write(writer);
            writer.EndObject();
            return std::string(buffer.GetString(), buffer.GetSize());
        }
    };

    /** 宿主侧内部控制任务回复基类 */
    class FReply : public FTask
    {
    public:
        FReply() = default;
        ~FReply() override = default;

        uint32_t flag() const override
        {
            return 0U;
        }
    };

} // namespace runtime

#endif
