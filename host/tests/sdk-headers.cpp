#include "sdk-headers.c"
#include "runtime-sdk-cpp.h"
#include "runtime-sdk.hpp"

namespace sdk_header_tests
{
    /** 编译期验证 runtime-sdk.hpp 在 C++98/03 标准模式下仍可无错编译与调用 */
    inline void verifyCxx98RuntimeSdkHpp()
    {
        rapidlink::RuntimeHost rt;
        (void)rt.abiVersion();
        (void)rt.envelopeVersion();
        (void)rapidlink::host().eventCount();
    }
} // namespace sdk_header_tests
