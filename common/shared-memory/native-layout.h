#ifndef RAPIDLINK_SHARED_MEMORY_NATIVE_LAYOUT_H
#define RAPIDLINK_SHARED_MEMORY_NATIVE_LAYOUT_H

#include "protocol/wire-limits.h"
#include <cstddef>
#ifdef _WIN32
#include <windows.h>
#endif

namespace rapidlink
{
    namespace shm
    {
#ifdef _WIN32
        using Sequence = LONG;
        constexpr wchar_t kRequestSuffix[] = L".r";
        constexpr wchar_t kReplySuffix[] = L".w";
#else
        using Sequence = uint32_t;
        constexpr char kRequestSuffix[] = ".r";
        constexpr char kReplySuffix[] = ".w";
#endif

        constexpr size_t kCacheLineBytes = 128U;
        constexpr uint32_t kReplyNotifyOnRelease = 2U;

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
        struct alignas(kCacheLineBytes) ChunkSlot
        {
            /** 0 可写，1 已发布，2 已发布且释放时通知宿主（仅 reply）。原子操作由平台实现。 */
            volatile Sequence sequence;
            uint32_t size;
            alignas(16) uint8_t data[kSharedMemoryChunkBytes];
        };

        /** 客户端写 request，宿主写 reply。两个休眠标记各自独占一条缓存行。 */
        struct alignas(kCacheLineBytes) NativeLayout
        {
            ChunkSlot request;
            ChunkSlot reply;
            alignas(kCacheLineBytes) volatile Sequence requestWaiting;
            alignas(kCacheLineBytes) volatile Sequence replyWaiting;
        };
#ifdef _MSC_VER
#pragma warning(pop)
#endif

        // 固定已发布的映射 ABI，避免两端同时重编译掩盖与旧版本的布局差异。
        static_assert(sizeof(Sequence) == 4U, "Unexpected sequence width");
        static_assert(alignof(ChunkSlot) == 128U && sizeof(ChunkSlot) == 1048704U, "Unexpected slot layout");
        static_assert(offsetof(ChunkSlot, sequence) == 0U && offsetof(ChunkSlot, size) == 4U &&
                          offsetof(ChunkSlot, data) == 16U,
                      "Unexpected slot offsets");
        static_assert(alignof(NativeLayout) == 128U && sizeof(NativeLayout) == 2097664U, "Unexpected mapping layout");
        static_assert(offsetof(NativeLayout, request) == 0U && offsetof(NativeLayout, reply) == 1048704U &&
                          offsetof(NativeLayout, requestWaiting) == 2097408U &&
                          offsetof(NativeLayout, replyWaiting) == 2097536U,
                      "Unexpected mapping offsets");
    } // namespace shm
} // namespace rapidlink

#endif
