#ifndef RAPIDLINK_TASK_CONNECTION_RECORD_H
#define RAPIDLINK_TASK_CONNECTION_RECORD_H

#include <cstdint>
#include <vector>

namespace rapidlink
{
    /** 已连接对端的协议和身份快照 */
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
