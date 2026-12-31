#ifndef RAPIDLINK_RUNTIME_SDK_C_H
#define RAPIDLINK_RUNTIME_SDK_C_H

#include "../../include/runtime-sdk.h"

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
#define RAPIDLINK_HOST_LOADER_INLINE static __inline
#else
#define RAPIDLINK_HOST_LOADER_INLINE static inline
#endif

#ifdef __cplusplus
extern "C"
{
#endif

/** 加载器的返回状态。动态库加载及符号解析结果与运行时业务接口的布尔返回值分开判断。 */
typedef int32_t runtime_sdk_status_t;
enum
{
    RUNTIME_SDK_OK = 0,
    RUNTIME_SDK_INVALID_ARGUMENT = 1,
    RUNTIME_SDK_INVALID_STATE = 2,
    RUNTIME_SDK_ABI_MISMATCH = 3
};

/** 动态库导出函数表。成功打开后才可调用，模块卸载后不得继续使用其中的函数指针。 */
typedef struct runtime_sdk_api
{
    uint32_t(RUNTIME_SDK_CALL *runtime_abi_version)(void);
    uint32_t(RUNTIME_SDK_CALL *runtime_envelope_version)(void);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_init)(const runtime_init_options_t *options);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_init_external)(const runtime_init_options_t *options,
                                                                runtime_wakeup_callback_t onWakeup, void *userData);
    void(RUNTIME_SDK_CALL *runtime_destroy)(void);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_poll)(void);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_is_in_sync_wait)(void);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_host_info)(runtime_host_info_t **outInfo);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_list_hosts)(runtime_host_info_t **outHosts, uint32_t *outCount);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_client_info)(uint32_t clientId, runtime_client_info_t **outInfo);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_list_clients)(runtime_client_info_t **outClients, uint32_t *outCount);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_close_client)(uint32_t clientId);
    uint32_t(RUNTIME_SDK_CALL *runtime_on)(const runtime_callbacks_t *callbacks);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_off)(uint32_t listenerId);
    uint32_t(RUNTIME_SDK_CALL *runtime_event_count)(uint32_t flag);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_event_envelopes)(uint32_t flag, runtime_event_item_t **outItems,
                                                                  uint32_t *outCount);
    uint64_t(RUNTIME_SDK_CALL *runtime_task)(const runtime_task_options_t *options);
    uint64_t(RUNTIME_SDK_CALL *runtime_stream)(const runtime_stream_options_t *options);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_reply)(const runtime_reply_options_t *options);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_reply_error)(const runtime_reply_options_t *options);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_cancel)(const runtime_cancel_options_t *options);
    uint64_t(RUNTIME_SDK_CALL *runtime_async_task)(const runtime_task_options_t *options,
                                                   runtime_task_callback_t callback, void *userData);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_async_stream)(const runtime_stream_options_t *options,
                                                               runtime_stream_callback_t callback, void *userData);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_sync_task)(const runtime_task_options_t *options,
                                                            runtime_reply_buffer_t *out);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_sync_stream)(const runtime_stream_options_t *options,
                                                              runtime_envelope_t **outReply);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_event)(const runtime_event_options_t *options);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_async_event)(const runtime_event_options_t *options,
                                                              runtime_event_callback_t callback, void *userData);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_sync_event)(const runtime_event_options_t *options,
                                                             runtime_envelope_t **outReply);
    void(RUNTIME_SDK_CALL *runtime_free)(const void *ptr);
    /** 加载器专用。拒绝卸载时保留模块和当前运行时。 */
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_try_destroy)(void);
    runtime_sdk_bool_t(RUNTIME_SDK_CALL *runtime_is_fast_channel)(uint32_t clientId);
} runtime_sdk_api_t;

/** 模块句柄和与之配套的 API 表。首次打开前将结构体清零。 */
typedef struct runtime_sdk_library
{
    void *module;
    runtime_sdk_api_t api;
} runtime_sdk_library_t;

/**
 * 仅在初始化线程、所有回调和调用栈退出后卸载。回调内只能请求 runtime_destroy。
 * 非所属线程或仍在回调栈中时保留模块，调用方可在外层返回后重试。
 */
RAPIDLINK_HOST_LOADER_INLINE void runtime_sdk_close(runtime_sdk_library_t *library)
{
    void *module;
    if (library == NULL || library->module == NULL)
    {
        return;
    }
    if (library->api.runtime_try_destroy == NULL || !library->api.runtime_try_destroy())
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

/** 只检查模块是否已装入，宿主服务是否启动由 runtime_init 的结果决定。 */
RAPIDLINK_HOST_LOADER_INLINE runtime_sdk_bool_t runtime_sdk_is_loaded(const runtime_sdk_library_t *library)
{
    return library != NULL && library->module != NULL ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

/** 按路径装入运行库并绑定所需符号。必需符号缺失、ABI 或 Envelope 版本不匹配时回收模块。 */
RAPIDLINK_HOST_LOADER_INLINE runtime_sdk_status_t runtime_sdk_open(runtime_sdk_library_t *library, const char *path)
{
    struct runtime_sdk_binding
    {
        const char *name;
        size_t offset;
        size_t size;
    };
    // 由同一字段生成符号名、偏移和指针大小，避免修改函数表时三处不一致。
#define RAPIDLINK_HOST_BIND(field)                                                                                     \
    {                                                                                                                  \
        #field, offsetof(runtime_sdk_api_t, field), sizeof(library->api.field)                                         \
    }
    static const struct runtime_sdk_binding bindings[] = {
        RAPIDLINK_HOST_BIND(runtime_abi_version),
        RAPIDLINK_HOST_BIND(runtime_envelope_version),
        RAPIDLINK_HOST_BIND(runtime_init),
        RAPIDLINK_HOST_BIND(runtime_init_external),
        RAPIDLINK_HOST_BIND(runtime_destroy),
        RAPIDLINK_HOST_BIND(runtime_poll),
        RAPIDLINK_HOST_BIND(runtime_is_in_sync_wait),
        RAPIDLINK_HOST_BIND(runtime_host_info),
        RAPIDLINK_HOST_BIND(runtime_list_hosts),
        RAPIDLINK_HOST_BIND(runtime_client_info),
        RAPIDLINK_HOST_BIND(runtime_list_clients),
        RAPIDLINK_HOST_BIND(runtime_close_client),
        RAPIDLINK_HOST_BIND(runtime_on),
        RAPIDLINK_HOST_BIND(runtime_off),
        RAPIDLINK_HOST_BIND(runtime_event_count),
        RAPIDLINK_HOST_BIND(runtime_event_envelopes),
        RAPIDLINK_HOST_BIND(runtime_task),
        RAPIDLINK_HOST_BIND(runtime_stream),
        RAPIDLINK_HOST_BIND(runtime_reply),
        RAPIDLINK_HOST_BIND(runtime_reply_error),
        RAPIDLINK_HOST_BIND(runtime_cancel),
        RAPIDLINK_HOST_BIND(runtime_async_task),
        RAPIDLINK_HOST_BIND(runtime_async_stream),
        RAPIDLINK_HOST_BIND(runtime_sync_task),
        RAPIDLINK_HOST_BIND(runtime_sync_stream),
        RAPIDLINK_HOST_BIND(runtime_event),
        RAPIDLINK_HOST_BIND(runtime_async_event),
        RAPIDLINK_HOST_BIND(runtime_sync_event),
        RAPIDLINK_HOST_BIND(runtime_try_destroy),
        RAPIDLINK_HOST_BIND(runtime_free),
        RAPIDLINK_HOST_BIND(runtime_is_fast_channel),
    };
#undef RAPIDLINK_HOST_BIND

    size_t i;
    void *module = NULL;

    if (library == NULL || path == NULL)
    {
        return RUNTIME_SDK_INVALID_ARGUMENT;
    }
    if (runtime_sdk_is_loaded(library))
    {
        return RUNTIME_SDK_INVALID_STATE;
    }
    memset(library, 0, sizeof(*library));

#if defined(_WIN32)
    {
        int required = MultiByteToWideChar(CP_UTF8, 0, path, -1, 0, 0);
        wchar_t *wide = NULL;
        if (required <= 0)
        {
            return RUNTIME_SDK_INVALID_STATE;
        }
        wide = (wchar_t *)malloc((size_t)required * sizeof(wchar_t));
        if (wide == NULL)
        {
            return RUNTIME_SDK_INVALID_STATE;
        }
        if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, required) <= 0)
        {
            free(wide);
            return RUNTIME_SDK_INVALID_STATE;
        }
        module = (void *)LoadLibraryW(wide);
        free(wide);
    }
#else
    module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
    if (module == NULL)
    {
        return RUNTIME_SDK_INVALID_STATE;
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
        return RUNTIME_SDK_INVALID_STATE;
    }

    if (library->api.runtime_abi_version() != RUNTIME_SDK_ABI_VERSION ||
        library->api.runtime_envelope_version() != RAPIDLINK_SDK_ENVELOPE_VERSION)
    {
#if defined(_WIN32)
        FreeLibrary((HMODULE)module);
#else
        dlclose(module);
#endif
        memset(library, 0, sizeof(*library));
        return RUNTIME_SDK_ABI_MISMATCH;
    }

    library->module = module;
    return RUNTIME_SDK_OK;
}

#undef RAPIDLINK_HOST_LOADER_INLINE

#ifdef __cplusplus
}
#endif

#endif
