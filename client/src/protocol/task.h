#ifndef CLIENT_TASK_H
#define CLIENT_TASK_H

#include "envelope.h"
#include "rapidjson/document.h"
#include <cstdint>
#include <string>
#include <vector>

/** 客户端内部控制帧共用的 JSON 与 Envelope 编解码工具。 */
namespace Task
{
    /** 构造最小标准 JSON 空对象 "{}" 字节流 */
    inline std::vector<uint8_t> encodeEmptyObject()
    {
        return {static_cast<uint8_t>('{'), static_cast<uint8_t>('}')};
    }

    /** 解析并校验 UTF-8 标准 JSON 对象载荷 */
    inline bool parseJsonObject(const uint8_t *data, uint32_t len, rapidjson::Document &outDoc)
    {
        if (data == nullptr || len == 0U)
        {
            return false;
        }
        outDoc.Parse(reinterpret_cast<const char *>(data), static_cast<size_t>(len));
        return !outDoc.HasParseError() && outDoc.IsObject();
    }

    /** 将标准 JSON 载荷打包为含 48 字节包头的二进制 Envelope 帧 */
    inline std::vector<uint8_t> encodeEnvelopePacket(uint32_t version, uint64_t id, uint16_t type, uint16_t ctrl,
                                                     uint32_t taskFlag, const uint8_t *payload, uint32_t payloadLen)
    {
        envelope_t envelope = {};
        envelope.version = version;
        envelope.type = type;
        envelope.ctrl = ctrl;
        envelope.id = id;
        envelope.flag = taskFlag;
        envelope.payload = payload;
        envelope.payloadLen = payloadLen;

        uint8_t *encoded = nullptr;
        uint32_t encodedLen = 0U;
        if (envelope_encode(&envelope, encoded, &encodedLen) != ENVELOPE_TRUE || encoded == nullptr)
        {
            delete[] encoded;
            return {};
        }
        std::vector<uint8_t> packet(encoded, encoded + encodedLen);
        delete[] encoded;
        return packet;
    }
} // namespace Task

#endif
