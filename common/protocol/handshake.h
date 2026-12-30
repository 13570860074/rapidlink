#ifndef RAPIDLINK_PROTOCOL_HANDSHAKE_H
#define RAPIDLINK_PROTOCOL_HANDSHAKE_H

#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"
#include <cstdint>

namespace rapidlink
{
    namespace handshake
    {
        constexpr char kProtocol[] = "rapidlink";
        constexpr uint32_t kVersion = 1U;

        inline void writeSyncFlag(rapidjson::Writer<rapidjson::StringBuffer> &writer)
        {
            writer.Key("syncFlag");
            writer.Bool(true);
        }

        /** 未声明能力的旧端继续走兼容路径。 */
        inline bool supportsSyncFlag(const rapidjson::Value::ConstObject &obj)
        {
            return obj.HasMember("syncFlag") && obj["syncFlag"].IsTrue();
        }
    } // namespace handshake
} // namespace rapidlink

#endif
