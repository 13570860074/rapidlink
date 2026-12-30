#ifndef RAPIDLINK_HOST_CONNECTION_TYPES_H
#define RAPIDLINK_HOST_CONNECTION_TYPES_H

#include <cstdint>
#include <vector>

namespace rapidlink
{
    /** 已连接客户端身份记录快照 */
    struct FClientRecord
    {
        uint32_t clientId = 0U;
        uint32_t processId = 0U;
        uint32_t envelopeProtoVersion = 0U;
        std::vector<uint8_t> metadata;
        bool syncFlag = false;
        bool closing = false;
    };
} // namespace rapidlink

#endif
