#ifndef FTASK_H
#define FTASK_H

#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"
#include <cstddef>
#include <cstdint>
#include <string>

namespace rapidlink
{

    /**
     * 宿主侧内部控制任务数据与编解码基类：
     * 派生类通过重写 read / write 完成标准 UTF-8 JSON 字段读写，不包含业务状态或消息发送行为。
     */
    class FTask
    {
    public:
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

        /** 控制请求统一使用 JSON 对象，无参数时发送 {}。 */
        bool parse(const uint8_t *data, uint32_t len)
        {
            if (data == NULL || len == 0U)
            {
                return false;
            }
            rapidjson::Document doc;
            doc.Parse(reinterpret_cast<const char *>(data), static_cast<size_t>(len));
            if (doc.HasParseError() || !doc.IsObject())
            {
                return false;
            }
            const rapidjson::Value &root = doc;
            return this->read(root.GetObject());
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

} // namespace rapidlink

#endif
