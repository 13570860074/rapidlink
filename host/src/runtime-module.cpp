#ifdef _WIN32
#include <windows.h>

HINSTANCE _hdllInstance = NULL;

/** Runtime 模块句柄保存处，资源、窗口和隐藏调度窗口都会依赖它 */
BOOL WINAPI DllMain(HINSTANCE hInstance, DWORD dwReason, LPVOID lpReserved)
{
    (void)lpReserved;
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        _hdllInstance = hInstance;
        ::DisableThreadLibraryCalls(hInstance);
    }
    return TRUE;
}

#elif defined(__APPLE__) && defined(RUNTIME_DEBUG_HOST)
#include "runtime-sdk.h"
#include <CoreFoundation/CoreFoundation.h>
#include <cstdio>

int main()
{
    runtime_init_options_t options = {};
    options.hostType = "runtime-debug-host";
    if (!runtime_init(&options))
    {
        std::fprintf(stderr, "runtime_init failed\n");
        runtime_destroy();
        return 1;
    }

    std::printf("Runtime initialized: ABI %u, envelope %u\n",
                runtime_abi_version(), runtime_envelope_version());
    std::fflush(stdout);

    // 与宿主的 RunLoop 一样在主线程处理 dispatch_get_main_queue() 中的任务。
    CFRunLoopRun();
}
#endif

#include <iostream>


