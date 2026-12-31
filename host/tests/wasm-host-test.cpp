#include "runtime-sdk.h"

// 强制链接实际的 Host 初始化与轮询路径，让 Emscripten 处理库内的 EM_ASM 和 EM_JS。
int main()
{
    const uint8_t metadata[] = {0, 255};
    const runtime_init_options_t options = {"wasm-test", sizeof(metadata), metadata};
    if (!runtime_init_external(&options, nullptr, nullptr))
    {
        return 1;
    }
    runtime_poll();
    runtime_host_info_t *info = nullptr;
    const bool valid = runtime_host_info(&info) && info && info->hostPort == 100001 && info->envelopeProtoVersion == 1;
    runtime_free(info);
    runtime_destroy();
    return valid ? 0 : 1;
}
