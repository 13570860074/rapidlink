#ifndef RAPIDLINK_HOST_INFO_H
#define RAPIDLINK_HOST_INFO_H

#include "protocol/wire-limits.h"
#include <string>
#include <vector>

namespace rapidlink
{
    /** 握手、信息查询与宿主发现共用的宿主快照。 */
    struct HostRecord
    {
        int32_t hostPort = 0;
        uint32_t processId = 0U;
        uint32_t envelopeProtoVersion = 1U;
        std::string hostType;
        std::vector<uint8_t> metadata;
    };
} // namespace rapidlink

#endif
