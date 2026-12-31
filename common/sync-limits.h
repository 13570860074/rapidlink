#ifndef RAPIDLINK_SYNC_LIMITS_H
#define RAPIDLINK_SYNC_LIMITS_H

#include <cstdint>

namespace rapidlink
{
    /** 每端独立限制尚未退栈的同步调用层数。仅保护本地栈，不参与协议协商。 */
    constexpr uint32_t kMaxSyncDepth = 64U;
} // namespace rapidlink

#endif
