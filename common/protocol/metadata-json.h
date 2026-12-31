#ifndef RAPIDLINK_METADATA_JSON_H
#define RAPIDLINK_METADATA_JSON_H

#include "FEncoding.h"
#include "protocol/host-info.h"
#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"

namespace rapidlink
{
    /** 宿主与客户端共用的 metadata 字段编解码，大小限制按解码后的字节数计算。 */
    class FMetadataJson
    {
      public:
        static bool read(const rapidjson::Value::ConstObject &obj, std::vector<uint8_t> &out)
        {
            out.clear();
            const auto encoding = obj.FindMember("metadataEncoding");
            if (encoding != obj.MemberEnd() && !encoding->value.IsString())
            {
                return false;
            }
            const auto metadata = obj.FindMember("metadata");
            if (metadata == obj.MemberEnd())
            {
                return true;
            }
            return decode(metadata->value, encoding != obj.MemberEnd() && encoding->value == "base64", out);
        }

        static bool decode(const rapidjson::Value &value, bool base64, std::vector<uint8_t> &out)
        {
            if (!value.IsString())
            {
                return false;
            }
            if (base64)
            {
                return FEncoding::base64Decode(std::string(value.GetString(), value.GetStringLength()), out) &&
                       out.size() <= kMaxMetadataSize;
            }
            if (value.GetStringLength() > kMaxMetadataSize)
            {
                return false;
            }
            const auto *bytes = reinterpret_cast<const uint8_t *>(value.GetString());
            out.assign(bytes, bytes + value.GetStringLength());
            return true;
        }

        /** 空值省略，文本直接写入，其余数据采用 Base64。 */
        static void write(rapidjson::Writer<rapidjson::StringBuffer> &writer, const std::vector<uint8_t> &metadata)
        {
            if (metadata.empty())
            {
                return;
            }
            const bool text = FEncoding::isValidPrintableUtf8(metadata);
            writer.Key("metadata");
            if (text)
            {
                writer.String(reinterpret_cast<const char *>(metadata.data()),
                              static_cast<rapidjson::SizeType>(metadata.size()));
            }
            else
            {
                const std::string b64 = FEncoding::base64Encode(metadata.data(), metadata.size());
                writer.String(b64.c_str(), static_cast<rapidjson::SizeType>(b64.size()));
            }
            writer.Key("metadataEncoding");
            writer.String(text ? "utf8" : "base64");
        }
    };
} // namespace rapidlink

#endif
