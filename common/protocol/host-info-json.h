#ifndef RAPIDLINK_HOST_INFO_JSON_H
#define RAPIDLINK_HOST_INFO_JSON_H

#include "protocol/metadata-json.h"

namespace rapidlink
{
    /** 保留已有客户端发现列表的 JSON 字段顺序。 */
    enum class HostFieldOrder
    {
        Host,
        ClientList
    };

    /** 写入宿主信息字段。只有初始化握手需要附带分配给当前连接的 clientId。 */
    inline void writeHostInfoFields(rapidjson::Writer<rapidjson::StringBuffer> &writer, const HostRecord &host,
                                    uint32_t clientId = 0U, HostFieldOrder order = HostFieldOrder::Host)
    {
        const auto writeType = [&]()
        {
            writer.Key("hostType");
            writer.String(host.hostType.c_str(), static_cast<rapidjson::SizeType>(host.hostType.size()));
        };
        writer.Key("hostPort");
        writer.Int(host.hostPort);
        if (order == HostFieldOrder::ClientList)
        {
            writeType();
        }
        writer.Key("processId");
        writer.Uint(host.processId);
        writer.Key("envelopeProtoVersion");
        writer.Uint(host.envelopeProtoVersion);
        if (clientId > 0U)
        {
            writer.Key("clientId");
            writer.Uint(clientId);
        }
        if (order == HostFieldOrder::Host)
        {
            writeType();
        }
        FMetadataJson::write(writer, host.metadata);
    }
} // namespace rapidlink

#endif
