#pragma once
#include <thread>
#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
#elif defined(__i386__) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace rapidlink
{
    /** 轻量自旋提示，避免同步等待持续占满执行单元 */
    inline void spinPause()
    {
#if defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__)
        _mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
        __asm__ volatile("yield" ::: "memory");
#else
        std::this_thread::yield();
#endif
    }
} // namespace rapidlink
