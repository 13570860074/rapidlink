#ifndef RAPIDLINK_COMMON_HOST_RECORD_H
#define RAPIDLINK_COMMON_HOST_RECORD_H

#include "protocol/host-info-json.h"

namespace rapidlink
{
    namespace detail
    {
        /** 仅本地注册记录要求有效的端口和 PID。握手中的 PID 可以为零。 */
        inline bool parseHostRecordJson(const std::string &raw, HostRecord &out)
        {
            out = HostRecord{};
            if (raw.find('\0') != std::string::npos)
            {
                return false;
            }
            rapidjson::Document doc;
            doc.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseIterativeFlag>(raw.data(), raw.size());
            if (doc.HasParseError() || !doc.IsObject())
            {
                return false;
            }

            const auto port = doc.FindMember("hostPort");
            const auto pid = doc.FindMember("processId");
            const auto version = doc.FindMember("envelopeProtoVersion");
            const auto type = doc.FindMember("hostType");
            const auto end = doc.MemberEnd();
            if (port == end || !port->value.IsInt() || port->value.GetInt() <= 0 || pid == end ||
                !pid->value.IsUint() || pid->value.GetUint() == 0U ||
                (version != end && (!version->value.IsUint() || version->value.GetUint() == 0U)) ||
                (type != end && !type->value.IsString()))
            {
                return false;
            }

            const rapidjson::Value &root = doc;
            if (!FMetadataJson::read(root.GetObject(), out.metadata))
            {
                return false;
            }
            out.hostPort = port->value.GetInt();
            out.processId = pid->value.GetUint();
            if (version != end)
            {
                out.envelopeProtoVersion = version->value.GetUint();
            }
            if (type != end)
            {
                out.hostType.assign(type->value.GetString(), type->value.GetStringLength());
            }
            return true;
        }

        /** 文件记录、宿主列表和当前宿主信息共用同一套字段。 */
        inline void writeHostRecord(rapidjson::Writer<rapidjson::StringBuffer> &writer, const HostRecord &rec,
                                    HostFieldOrder order = HostFieldOrder::Host)
        {
            writer.StartObject();
            writeHostInfoFields(writer, rec, 0U, order);
            writer.EndObject();
        }

        inline std::string serializeHostRecordJson(const HostRecord &rec)
        {
            rapidjson::StringBuffer buffer;
            rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
            writeHostRecord(writer, rec);
            return std::string(buffer.GetString(), buffer.GetSize());
        }
    } // namespace detail

    /** 本机宿主发现列表，包括无宿主时的空列表。 */
    inline std::string serializeHostListJson(const std::vector<HostRecord> &hosts,
                                             HostFieldOrder order = HostFieldOrder::Host)
    {
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        writer.StartObject();
        writer.Key("magic");
        writer.String("RAPIDLINK_V1");
        writer.Key("hosts");
        writer.StartArray();
        for (const auto &record : hosts)
        {
            detail::writeHostRecord(writer, record, order);
        }
        writer.EndArray();
        writer.EndObject();
        return std::string(buffer.GetString(), buffer.GetSize());
    }

    /** /info 同时提供 host 与 hosts[0]，复用同一份已编码记录，避免重复执行 Base64 编码。 */
    inline std::string serializeHostInfoJson(const HostRecord &rec)
    {
        const std::string item = detail::serializeHostRecordJson(rec);
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        writer.StartObject();
        writer.Key("magic");
        writer.String("RAPIDLINK_V1");
        writer.Key("host");
        writer.RawValue(item.data(), item.size(), rapidjson::kObjectType);
        writer.Key("hosts");
        writer.StartArray();
        writer.RawValue(item.data(), item.size(), rapidjson::kObjectType);
        writer.EndArray();
        writer.EndObject();
        return std::string(buffer.GetString(), buffer.GetSize());
    }
} // namespace rapidlink

#endif
