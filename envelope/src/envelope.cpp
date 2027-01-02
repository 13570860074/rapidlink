#include "envelope.h"
#include <cstring>
#include <new>

namespace
{
    /** V1 接受的全部控制位。具体消息类型的组合限制由 envelope_valid 检查。 */
    const uint16_t kAllowedCtrlMask =
        ENVELOPE_CTRL_OPEN | ENVELOPE_CTRL_END | ENVELOPE_CTRL_EXPECT_REPLY | ENVELOPE_CTRL_ERROR | ENVELOPE_CTRL_SYNC;

    /** 线格式固定为小端，逐字节读写允许输入地址未对齐。 */
    uint16_t read_u16(const uint8_t *bytes)
    {
        return static_cast<uint16_t>(bytes[0]) | static_cast<uint16_t>(static_cast<uint16_t>(bytes[1]) << 8);
    }

    void write_u16(uint8_t *bytes, uint16_t value)
    {
        bytes[0] = static_cast<uint8_t>(value);
        bytes[1] = static_cast<uint8_t>(value >> 8);
    }

    uint32_t read_u32(const uint8_t *bytes)
    {
        return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) |
               (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
    }

    void write_u32(uint8_t *bytes, uint32_t value)
    {
        bytes[0] = static_cast<uint8_t>(value);
        bytes[1] = static_cast<uint8_t>(value >> 8);
        bytes[2] = static_cast<uint8_t>(value >> 16);
        bytes[3] = static_cast<uint8_t>(value >> 24);
    }

    uint64_t read_u64(const uint8_t *bytes)
    {
        return static_cast<uint64_t>(read_u32(bytes)) | (static_cast<uint64_t>(read_u32(bytes + 4)) << 32);
    }

    void write_u64(uint8_t *bytes, uint64_t value)
    {
        write_u32(bytes, static_cast<uint32_t>(value));
        write_u32(bytes + 4, static_cast<uint32_t>(value >> 32));
    }

    /** 完整编码和仅写包头共用字段偏移。payload 指针只在进程内有效，线上只写长度。 */
    void write_header_v1(uint8_t *outHeader, const envelope_t *envelope)
    {
        write_u32(outHeader, envelope->version);
        write_u16(outHeader + 4, envelope->type);
        write_u16(outHeader + 6, envelope->ctrl);
        write_u64(outHeader + 8, envelope->id);
        write_u64(outHeader + 16, envelope->seq);
        write_u64(outHeader + 24, envelope->causalityId);
        write_u64(outHeader + 32, envelope->reserved);
        write_u32(outHeader + 40, envelope->flag);
        write_u32(outHeader + 44, envelope->payloadLen);
    }

    // 载荷可能来自正在复用的缓冲区。先移动数据再覆盖包头，允许源和目标重叠。
    void write_frame_v1(uint8_t *out, const envelope_t *envelope)
    {
        if (envelope->payloadLen != 0U)
        {
            std::memmove(out + ENVELOPE_HEADER_SIZE_VERSION1, envelope->payload, envelope->payloadLen);
        }
        write_header_v1(out, envelope);
    }

    /** 编码和解码共用语义校验，先检查版本和控制位，再检查消息类型、标识及载荷边界。 */
    bool envelope_valid(const envelope_t *envelope)
    {
        if (envelope == NULL)
        {
            return false;
        }
        if (envelope->version != ENVELOPE_PROTO_VERSION_V1)
        {
            return false;
        }
        if ((envelope->ctrl & static_cast<uint16_t>(~kAllowedCtrlMask)) != 0U ||
            ((envelope->ctrl & ENVELOPE_CTRL_SYNC) != 0U && (envelope->ctrl & ENVELOPE_CTRL_EXPECT_REPLY) == 0U))
        {
            return false;
        }

        switch (envelope->type)
        {
        case ENVELOPE_MESSAGE_REQUEST:
            if ((envelope->ctrl & (ENVELOPE_CTRL_OPEN | ENVELOPE_CTRL_END | ENVELOPE_CTRL_ERROR)) != 0U)
            {
                return false;
            }
            if ((envelope->ctrl & ENVELOPE_CTRL_EXPECT_REPLY) != 0U && envelope->id == 0ULL)
            {
                return false;
            }
            break;
        case ENVELOPE_MESSAGE_RESPONSE:
            if (envelope->id == 0ULL || (envelope->ctrl & static_cast<uint16_t>(~ENVELOPE_CTRL_ERROR)) != 0U)
            {
                return false;
            }
            break;
        case ENVELOPE_MESSAGE_STREAM:
        case ENVELOPE_MESSAGE_EVENT:
            if (envelope->id == 0ULL)
            {
                return false;
            }
            if ((envelope->ctrl & ENVELOPE_CTRL_ERROR) != 0U)
            {
                return false;
            }
            if ((envelope->ctrl & (ENVELOPE_CTRL_OPEN | ENVELOPE_CTRL_END)) == (ENVELOPE_CTRL_OPEN | ENVELOPE_CTRL_END))
            {
                return false;
            }
            break;
        case ENVELOPE_MESSAGE_CANCEL:
            if (envelope->id == 0ULL || envelope->ctrl != ENVELOPE_CTRL_NONE)
            {
                return false;
            }
            break;
        default:
            return false;
        }

        if (envelope->payloadLen > 0U && envelope->payload == NULL)
        {
            return false;
        }
        if (envelope->payloadLen > UINT32_MAX - ENVELOPE_HEADER_SIZE_VERSION1)
        {
            return false;
        }
        return true;
    }
} // namespace

extern "C" ENVELOPE_EXPORT uint32_t ENVELOPE_CALL envelope_proto_version(void)
{
    return ENVELOPE_PROTO_VERSION_V1;
}

extern "C" ENVELOPE_EXPORT uint32_t ENVELOPE_CALL envelope_header_size(const uint32_t version)
{
    const uint32_t targetVersion = version == 0U ? envelope_proto_version() : version;
    if (targetVersion == ENVELOPE_PROTO_VERSION_V1)
    {
        return ENVELOPE_HEADER_SIZE_VERSION1;
    }
    return 0U;
}

/** 读取版本只需前 4 字节，其他字段要求包头完整。校验整帧请调用 envelope_decode。 */
extern "C" ENVELOPE_EXPORT uint32_t ENVELOPE_CALL envelope_payload_version(const uint8_t *data, uint32_t len)
{
    if (data == NULL || len < 4U)
    {
        return 0U;
    }
    return read_u32(data);
}

extern "C" ENVELOPE_EXPORT uint16_t ENVELOPE_CALL envelope_payload_type(const uint8_t *data, uint32_t len)
{
    if (data == NULL || len < 4U)
    {
        return 0U;
    }
    const uint32_t version = read_u32(data);
    if (version == ENVELOPE_PROTO_VERSION_V1 && len >= ENVELOPE_HEADER_SIZE_VERSION1)
    {
        return read_u16(data + 4);
    }
    return 0U;
}

extern "C" ENVELOPE_EXPORT uint16_t ENVELOPE_CALL envelope_payload_ctrl(const uint8_t *data, uint32_t len)
{
    if (data == NULL || len < 4U)
    {
        return 0U;
    }
    const uint32_t version = read_u32(data);
    if (version == ENVELOPE_PROTO_VERSION_V1 && len >= ENVELOPE_HEADER_SIZE_VERSION1)
    {
        return read_u16(data + 6);
    }
    return 0U;
}

extern "C" ENVELOPE_EXPORT uint64_t ENVELOPE_CALL envelope_payload_id(const uint8_t *data, uint32_t len)
{
    if (data == NULL || len < 4U)
    {
        return 0ULL;
    }
    const uint32_t version = read_u32(data);
    if (version == ENVELOPE_PROTO_VERSION_V1 && len >= ENVELOPE_HEADER_SIZE_VERSION1)
    {
        return read_u64(data + 8);
    }
    return 0ULL;
}

extern "C" ENVELOPE_EXPORT uint64_t ENVELOPE_CALL envelope_payload_seq(const uint8_t *data, uint32_t len)
{
    if (data == NULL || len < 4U)
    {
        return 0ULL;
    }
    const uint32_t version = read_u32(data);
    if (version == ENVELOPE_PROTO_VERSION_V1 && len >= ENVELOPE_HEADER_SIZE_VERSION1)
    {
        return read_u64(data + 16);
    }
    return 0ULL;
}

extern "C" ENVELOPE_EXPORT uint64_t ENVELOPE_CALL envelope_payload_causality_id(const uint8_t *data, uint32_t len)
{
    if (data == NULL || len < 4U)
    {
        return 0ULL;
    }
    const uint32_t version = read_u32(data);
    if (version == ENVELOPE_PROTO_VERSION_V1 && len >= ENVELOPE_HEADER_SIZE_VERSION1)
    {
        return read_u64(data + 24);
    }
    return 0ULL;
}

extern "C" ENVELOPE_EXPORT uint32_t ENVELOPE_CALL envelope_payload_flag(const uint8_t *data, uint32_t len)
{
    if (data == NULL || len < 4U)
    {
        return 0U;
    }
    const uint32_t version = read_u32(data);
    if (version == ENVELOPE_PROTO_VERSION_V1 && len >= ENVELOPE_HEADER_SIZE_VERSION1)
    {
        return read_u32(data + 40);
    }
    return 0U;
}

extern "C" ENVELOPE_EXPORT uint32_t ENVELOPE_CALL envelope_payload_len(const uint8_t *data, uint32_t len)
{
    if (data == NULL || len < 4U)
    {
        return 0U;
    }
    const uint32_t version = read_u32(data);
    if (version == ENVELOPE_PROTO_VERSION_V1 && len >= ENVELOPE_HEADER_SIZE_VERSION1)
    {
        return read_u32(data + 44);
    }
    return 0U;
}

extern "C" ENVELOPE_EXPORT envelope_bool_t ENVELOPE_CALL envelope_decode(const uint8_t *data, uint32_t len,
                                                                         envelope_t *envelope)
{
    if (envelope == NULL)
    {
        return ENVELOPE_FALSE;
    }
    if (data == NULL || len < ENVELOPE_HEADER_SIZE_VERSION1)
    {
        *envelope = envelope_t{};
        return ENVELOPE_FALSE;
    }

    const uint32_t version = read_u32(data);
    if (version == ENVELOPE_PROTO_VERSION_V1)
    {
        const uint32_t payloadLen = read_u32(data + 44);
        // 输入必须恰好包含一帧。多帧拼接由传输层先按长度拆分。
        if (payloadLen != len - ENVELOPE_HEADER_SIZE_VERSION1)
        {
            *envelope = envelope_t{};
            return ENVELOPE_FALSE;
        }
        envelope->version = version;
        envelope->type = read_u16(data + 4);
        envelope->ctrl = read_u16(data + 6);
        envelope->id = read_u64(data + 8);
        envelope->seq = read_u64(data + 16);
        envelope->causalityId = read_u64(data + 24);
        envelope->reserved = read_u64(data + 32);
        envelope->flag = read_u32(data + 40);
        envelope->payloadLen = payloadLen;
        // 载荷借用输入内存，调用者若要延期派发，需保留原缓冲区或复制载荷。
        envelope->payload = (payloadLen != 0U) ? (data + ENVELOPE_HEADER_SIZE_VERSION1) : NULL;
        if (!envelope_valid(envelope))
        {
            *envelope = envelope_t{};
            return ENVELOPE_FALSE;
        }
        return ENVELOPE_TRUE;
    }
    *envelope = envelope_t{};
    return ENVELOPE_FALSE;
}

extern "C" ENVELOPE_EXPORT uint32_t ENVELOPE_CALL envelope_encode_header(const envelope_t *envelope, uint8_t *outHeader,
                                                                         uint32_t headerCap)
{
    if (outHeader == NULL || headerCap < ENVELOPE_HEADER_SIZE_VERSION1 || !envelope_valid(envelope))
    {
        return 0U;
    }
    if (envelope->version == ENVELOPE_PROTO_VERSION_V1)
    {
        write_header_v1(outHeader, envelope);
        return ENVELOPE_HEADER_SIZE_VERSION1;
    }
    return 0U;
}

extern "C" ENVELOPE_EXPORT envelope_bool_t ENVELOPE_CALL envelope_encode(const envelope_t *envelope, uint8_t *&data,
                                                                         uint32_t *written)
{
    const uint32_t capacity = written ? *written : 0U;
    if (written)
    {
        *written = 0U;
    }
    if (!envelope_valid(envelope))
    {
        return ENVELOPE_FALSE;
    }

    const uint32_t size = ENVELOPE_HEADER_SIZE_VERSION1 + envelope->payloadLen;
    if (data && size <= capacity)
    {
        write_frame_v1(data, envelope);
    }
    else
    {
        uint8_t *buffer = new (std::nothrow) uint8_t[size];
        if (!buffer)
        {
            return ENVELOPE_FALSE;
        }
        // 扩容时输入载荷也可能借用旧数组，写完再释放。
        write_frame_v1(buffer, envelope);
        delete[] data;
        data = buffer;
    }
    if (written)
    {
        *written = size;
    }
    return ENVELOPE_TRUE;
}
