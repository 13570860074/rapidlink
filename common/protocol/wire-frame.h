#ifndef RAPIDLINK_WIRE_FRAME_H
#define RAPIDLINK_WIRE_FRAME_H

#include "envelope.h"
#include "wire-limits.h"

namespace rapidlink
{
    /** 共享内存按字节流拆帧。返回 false 表示无法确定边界，true 且长度为 0 表示还在等待包头。 */
    inline bool wireFrameLength(const uint8_t *data, uint32_t available, uint32_t headerSize, uint32_t &length)
    {
        length = 0U;
        // 读取 payloadLen 前先验证版本。未知版本与合法空载荷都会让 envelope_payload_len 返回 0。
        if (available >= sizeof(uint32_t) && envelope_payload_version(data, available) != ENVELOPE_PROTO_VERSION_V1)
        {
            return false;
        }
        if (available < headerSize)
        {
            return true;
        }
        const uint32_t payloadLen = envelope_payload_len(data, available);
        if (payloadLen > kMaxWireFrameBytes - headerSize)
        {
            return false;
        }
        length = headerSize + payloadLen;
        return true;
    }
} // namespace rapidlink

#endif
