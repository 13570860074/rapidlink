#ifndef RAPIDLINK_WIRE_LIMITS_H
#define RAPIDLINK_WIRE_LIMITS_H

#include <cstdint>

namespace rapidlink
{
    /** 元数据按解码后的字节数计算。 */
    constexpr uint32_t kMaxMetadataSize = 256U * 1024U;

    /** 完整信封（含包头）的上限，同样用于 WebSocket、HTTP 和共享内存重组。 */
    constexpr uint32_t kMaxWireFrameBytes = 64U * 1024U * 1024U;

    /** 单个共享内存槽的最大载荷，WASM 允许协商更小的分片。 */
    constexpr uint32_t kSharedMemoryChunkBytes = 1024U * 1024U;
} // namespace rapidlink

#endif
