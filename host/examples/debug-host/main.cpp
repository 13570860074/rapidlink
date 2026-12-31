/** 仅依赖公开 C ABI 的调试宿主。使用 --once 在首个客户端断开后退出。 */
#include "runtime-sdk.h"
#include <cstdio>
#include <cstring>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace
{
    const std::thread::id owner = std::this_thread::get_id();
    bool once = false;

    void RUNTIME_SDK_CALL onOpen(void *, uint32_t clientId)
    {
        std::printf("[Open] client=%u\n", clientId);
    }

    void RUNTIME_SDK_CALL onClose(void *, uint32_t clientId)
    {
        std::printf("[Close] client=%u\n", clientId);
        if (once)
        {
#ifdef _WIN32
            ::PostQuitMessage(0);
#else
            CFRunLoopStop(CFRunLoopGetMain());
#endif
        }
    }

    /** 回显请求数据，便于检查跨进程二进制传输和流序号。 */
    void RUNTIME_SDK_CALL onMessage(void *, uint32_t clientId, const runtime_envelope_t *env)
    {
        const char *kind = env->type == RUNTIME_MESSAGE_STREAM  ? "Stream"
                           : env->type == RUNTIME_MESSAGE_EVENT ? "Event"
                                                                : "Task";
        std::printf("[%s] client=%u id=%llu seq=%llu flag=%u bytes=%u\n", kind, clientId,
                    static_cast<unsigned long long>(env->id), static_cast<unsigned long long>(env->seq), env->flag,
                    env->payloadLen);
        if (std::this_thread::get_id() != owner)
        {
            std::fprintf(stderr, "Unexpected callback thread\n");
            return;
        }
        if ((env->ctrl & RUNTIME_CTRL_EXPECT_REPLY) != 0)
        {
            runtime_reply_options_t reply = {};
            reply.clientId = clientId;
            reply.taskId = env->id;
            reply.seq = env->seq;
            reply.payload = env->payload;
            reply.payloadLen = env->payloadLen;
            if (!runtime_reply(&reply))
            {
                std::fprintf(stderr, "runtime_reply failed\n");
            }
        }
    }
} // namespace

int main(int argc, char **argv)
{
    once = argc == 2 && std::strcmp(argv[1], "--once") == 0;
    runtime_callbacks_t callbacks = {};
    callbacks.size = sizeof(callbacks);
    callbacks.onOpen = onOpen;
    callbacks.onClose = onClose;
    callbacks.onTask = callbacks.onStream = callbacks.onEvent = onMessage;

    runtime_init_options_t options = {};
    options.hostType = "runtime-debug-host";
    runtime_host_info_t *info = NULL;
    if (!runtime_on(&callbacks) || !runtime_init(&options) || !runtime_host_info(&info))
    {
        std::fprintf(stderr, "Failed to start debug host\n");
        runtime_destroy();
        return 1;
    }

    std::printf("RapidLink Host ABI=%u Envelope=%u pid=%u port=%d type=%s\n", runtime_abi_version(),
                runtime_envelope_version(), info->processId, info->hostPort, info->hostType);
    std::fflush(stdout);
    runtime_free(info);

    int result = 0;
#ifdef _WIN32
    MSG msg = {};
    BOOL status;
    while ((status = ::GetMessageW(&msg, NULL, 0, 0)) > 0)
    {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
    if (status == -1)
    {
        result = 1;
    }
#else
    CFRunLoopRun();
#endif
    runtime_destroy();
    return result;
}
