#ifndef RAPIDLINK_PROTOCOL_CONTROL_H
#define RAPIDLINK_PROTOCOL_CONTROL_H

#include <cstdint>

namespace rapidlink
{
    namespace control
    {
        constexpr uint32_t kInitHost = 0xFFFF0001U;
        constexpr uint32_t kInitClient = 0xFFFF0002U;
        constexpr uint32_t kQueryHostInfo = 0xFFFF0003U;
        constexpr uint32_t kCreateFastChannel = 0xFFFF0005U;
        constexpr uint32_t kCloseFastChannel = 0xFFFF0006U;
    } // namespace control
} // namespace rapidlink

#endif
