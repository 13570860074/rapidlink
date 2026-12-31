#ifndef RAPIDLINK_CLIENT_SDK_C_H
#define RAPIDLINK_CLIENT_SDK_C_H

#include "../../include/client-sdk.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

/* 头文件可只用于声明 API 表。未调用的辅助函数不应触发 -Wunused-function。 */
#if defined(_MSC_VER) && !defined(__cplusplus)
#define RAPIDLINK_CLIENT_LOADER_INLINE static __inline
#else
#define RAPIDLINK_CLIENT_LOADER_INLINE static inline
#endif

#ifdef __cplusplus
extern "C"
{
#endif

/** 加载器的返回状态。动态库加载及符号解析结果与运行时业务接口的布尔返回值分开判断。 */
typedef int32_t rl_client_sdk_status_t;
enum
{
    RL_CLIENT_OK = 0,
    RL_CLIENT_INVALID_ARGUMENT = 1,
    RL_CLIENT_INVALID_STATE = 2,
    RL_CLIENT_ABI_MISMATCH = 3
};

/** 动态库导出函数表。成功打开后才可调用，模块卸载后不得继续使用其中的函数指针。 */
typedef struct rl_client_sdk_api
{
    uint32_t(RUNTIME_SDK_CALL *rl_client_abi_version)(void);
    uint32_t(RUNTIME_SDK_CALL *rl_client_envelope_version)(void);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_init_external)(runtime_wakeup_callback_t wake, void *user);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_poll)(void);
    void(RUNTIME_SDK_CALL *rl_client_destroy)(void);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_try_destroy)(void);
    uint32_t(RUNTIME_SDK_CALL *rl_client_on)(const runtime_callbacks_t *callbacks);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_off)(uint32_t listenerId);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_list_hosts)(runtime_host_info_t **items, uint32_t *count);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_connect)(uint32_t port, const uint8_t *metadata, uint32_t size,
                                                            rl_client_connect_fn callback, void *user);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_host_info)(uint32_t clientId, runtime_host_info_t **out);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_close)(uint32_t clientId);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_is_fast_channel)(uint32_t clientId);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_is_in_sync_wait)(void);
    uint64_t(RUNTIME_SDK_CALL *rl_client_task)(const runtime_task_options_t *options);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_sync_task)(const runtime_task_options_t *options,
                                                              runtime_reply_buffer_t *out);
    uint64_t(RUNTIME_SDK_CALL *rl_client_async_task)(const runtime_task_options_t *options,
                                                     runtime_task_callback_t callback, void *user);
    uint64_t(RUNTIME_SDK_CALL *rl_client_stream)(const runtime_stream_options_t *options);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_sync_stream)(const runtime_stream_options_t *options,
                                                                runtime_envelope_t **out);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_async_stream)(const runtime_stream_options_t *options,
                                                                 runtime_stream_callback_t callback, void *user);
    uint64_t(RUNTIME_SDK_CALL *rl_client_subscribe)(const runtime_task_options_t *options);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_unsubscribe)(const runtime_event_options_t *options);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_event)(const runtime_event_options_t *options);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_sync_event)(const runtime_event_options_t *options,
                                                               runtime_envelope_t **out);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_async_event)(const runtime_event_options_t *options,
                                                                runtime_event_callback_t callback, void *user);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_reply)(const runtime_reply_options_t *options);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_reply_error)(const runtime_reply_options_t *options);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *rl_client_cancel)(const runtime_cancel_options_t *options);
    void(RUNTIME_SDK_CALL *rl_client_free)(const void *ptr);
} rl_client_sdk_api_t;

/** 模块句柄和与之配套的 API 表。首次打开前将结构体清零。 */
typedef struct rl_client_sdk_library
{
    void *module;
    rl_client_sdk_api_t api;
} rl_client_sdk_library_t;

/**
 * 仅在初始化线程、所有回调和调用栈退出后卸载。回调内只能请求 rl_client_destroy。
 * 非所属线程或仍在回调栈中时保留模块，调用方可在外层返回后重试。
 */
RAPIDLINK_CLIENT_LOADER_INLINE void rl_client_sdk_close(rl_client_sdk_library_t *library)
{
    void *module;
    if (library == NULL || library->module == NULL)
    {
        return;
    }
    if (library->api.rl_client_try_destroy == NULL || !library->api.rl_client_try_destroy())
    {
        return;
    }
    module = library->module;
    library->module = NULL;
#if defined(_WIN32)
    FreeLibrary((HMODULE)module);
#else
    dlclose(module);
#endif
    memset(library, 0, sizeof(*library));
}

/** 只检查模块是否已装入，客户端是否启动由 rl_client_init_external 的结果决定。 */
RAPIDLINK_CLIENT_LOADER_INLINE runtime_sdk_bool_t rl_client_sdk_is_loaded(const rl_client_sdk_library_t *library)
{
    return library != NULL && library->module != NULL ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

/** 按路径装入运行库并绑定所需符号。必需符号缺失、ABI 或 Envelope 版本不匹配时回收模块。 */
RAPIDLINK_CLIENT_LOADER_INLINE rl_client_sdk_status_t rl_client_sdk_open(rl_client_sdk_library_t *library,
                                                                         const char *path)
{
    struct rl_client_sdk_binding
    {
        const char *name;
        size_t offset;
        size_t size;
    };
    // 由同一字段生成符号名、偏移和指针大小，避免修改函数表时三处不一致。
#define RAPIDLINK_CLIENT_BIND(field)                                                                                   \
    {                                                                                                                  \
        #field, offsetof(rl_client_sdk_api_t, field), sizeof(library->api.field)                                       \
    }
    static const struct rl_client_sdk_binding bindings[] = {
        RAPIDLINK_CLIENT_BIND(rl_client_abi_version),
        RAPIDLINK_CLIENT_BIND(rl_client_envelope_version),
        RAPIDLINK_CLIENT_BIND(rl_client_init_external),
        RAPIDLINK_CLIENT_BIND(rl_client_poll),
        RAPIDLINK_CLIENT_BIND(rl_client_destroy),
        RAPIDLINK_CLIENT_BIND(rl_client_try_destroy),
        RAPIDLINK_CLIENT_BIND(rl_client_on),
        RAPIDLINK_CLIENT_BIND(rl_client_off),
        RAPIDLINK_CLIENT_BIND(rl_client_list_hosts),
        RAPIDLINK_CLIENT_BIND(rl_client_connect),
        RAPIDLINK_CLIENT_BIND(rl_client_host_info),
        RAPIDLINK_CLIENT_BIND(rl_client_close),
        RAPIDLINK_CLIENT_BIND(rl_client_is_fast_channel),
        RAPIDLINK_CLIENT_BIND(rl_client_is_in_sync_wait),
        RAPIDLINK_CLIENT_BIND(rl_client_task),
        RAPIDLINK_CLIENT_BIND(rl_client_sync_task),
        RAPIDLINK_CLIENT_BIND(rl_client_async_task),
        RAPIDLINK_CLIENT_BIND(rl_client_stream),
        RAPIDLINK_CLIENT_BIND(rl_client_sync_stream),
        RAPIDLINK_CLIENT_BIND(rl_client_async_stream),
        RAPIDLINK_CLIENT_BIND(rl_client_subscribe),
        RAPIDLINK_CLIENT_BIND(rl_client_unsubscribe),
        RAPIDLINK_CLIENT_BIND(rl_client_event),
        RAPIDLINK_CLIENT_BIND(rl_client_sync_event),
        RAPIDLINK_CLIENT_BIND(rl_client_async_event),
        RAPIDLINK_CLIENT_BIND(rl_client_reply),
        RAPIDLINK_CLIENT_BIND(rl_client_reply_error),
        RAPIDLINK_CLIENT_BIND(rl_client_cancel),
        RAPIDLINK_CLIENT_BIND(rl_client_free),
    };
#undef RAPIDLINK_CLIENT_BIND

    size_t i;
    void *module = NULL;

    if (library == NULL || path == NULL)
    {
        return RL_CLIENT_INVALID_ARGUMENT;
    }
    if (rl_client_sdk_is_loaded(library))
    {
        return RL_CLIENT_INVALID_STATE;
    }
    memset(library, 0, sizeof(*library));

#if defined(_WIN32)
    {
        int required = MultiByteToWideChar(CP_UTF8, 0, path, -1, 0, 0);
        wchar_t *wide = NULL;
        if (required <= 0)
        {
            return RL_CLIENT_INVALID_STATE;
        }
        wide = (wchar_t *)malloc((size_t)required * sizeof(wchar_t));
        if (wide == NULL)
        {
            return RL_CLIENT_INVALID_STATE;
        }
        if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, required) <= 0)
        {
            free(wide);
            return RL_CLIENT_INVALID_STATE;
        }
        module = (void *)LoadLibraryW(wide);
        free(wide);
    }
#else
    module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
    if (module == NULL)
    {
        return RL_CLIENT_INVALID_STATE;
    }

    // 按函数在表内的偏移写入地址，新增必需导出时应同步更新结构体和绑定清单。
    for (i = 0; i < sizeof(bindings) / sizeof(bindings[0]); ++i)
    {
        void *symbol = NULL;
#if defined(_WIN32)
        symbol = (void *)GetProcAddress((HMODULE)module, bindings[i].name);
#else
        symbol = dlsym(module, bindings[i].name);
#endif
        if (symbol == NULL || bindings[i].size != sizeof(symbol))
        {
            break;
        }
        memcpy((unsigned char *)&library->api + bindings[i].offset, &symbol, sizeof(symbol));
    }

    if (i != sizeof(bindings) / sizeof(bindings[0]))
    {
#if defined(_WIN32)
        FreeLibrary((HMODULE)module);
#else
        dlclose(module);
#endif
        memset(library, 0, sizeof(*library));
        return RL_CLIENT_INVALID_STATE;
    }

    if (library->api.rl_client_abi_version() != RL_CLIENT_ABI_VERSION ||
        library->api.rl_client_envelope_version() != RAPIDLINK_SDK_ENVELOPE_VERSION)
    {
#if defined(_WIN32)
        FreeLibrary((HMODULE)module);
#else
        dlclose(module);
#endif
        memset(library, 0, sizeof(*library));
        return RL_CLIENT_ABI_MISMATCH;
    }

    library->module = module;
    return RL_CLIENT_OK;
}

#undef RAPIDLINK_CLIENT_LOADER_INLINE

#ifdef __cplusplus
}
#endif

#endif
