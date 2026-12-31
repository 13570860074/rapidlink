#ifndef RAPIDLINK_CLIENT_SDK_CPP_H
#define RAPIDLINK_CLIENT_SDK_CPP_H

#include "../c/client-sdk-c.h"

#if !defined(RL_CLIENT_BUILD)

namespace rl_client_sdk_detail
{
    /** C++ 转发函数共用的当前 API 指针。表的存储由调用方或已加载的 library 持有。 */
    inline const rl_client_sdk_api_t *&current_api()
    {
        static const rl_client_sdk_api_t *instance = NULL;
        return instance;
    }
} // namespace rl_client_sdk_detail

/** 选择后续转发的目标。切换前须用原库释放其分配的结果，并结束正在执行的调用。 */
inline void rl_client_sdk_set_api_ptr(const rl_client_sdk_api_t *api)
{
    rl_client_sdk_detail::current_api() = api;
}

/** 解除当前 API 绑定，模块仍由持有 library 的调用方管理。 */
inline void rl_client_sdk_clear_api()
{
    rl_client_sdk_detail::current_api() = NULL;
}

inline uint32_t RUNTIME_SDK_CALL rl_client_abi_version(void)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_abi_version ? api->rl_client_abi_version() : 0;
}

inline uint32_t RUNTIME_SDK_CALL rl_client_envelope_version(void)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_envelope_version ? api->rl_client_envelope_version() : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_init_external(runtime_wakeup_callback_t wake, void *user)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_init_external ? api->rl_client_init_external(wake, user) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_poll(void)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_poll ? api->rl_client_poll() : 0;
}

inline void RUNTIME_SDK_CALL rl_client_destroy(void)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    if (api && api->rl_client_destroy)
        api->rl_client_destroy();
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_try_destroy(void)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_try_destroy ? api->rl_client_try_destroy() : 0;
}

inline uint32_t RUNTIME_SDK_CALL rl_client_on(const runtime_callbacks_t *callbacks)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_on ? api->rl_client_on(callbacks) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_off(uint32_t listenerId)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_off ? api->rl_client_off(listenerId) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_list_hosts(runtime_host_info_t **items, uint32_t *count)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    if (!api || !api->rl_client_list_hosts)
    {
        if (items)
            *items = NULL;
        if (count)
            *count = 0;
        return RUNTIME_SDK_FALSE;
    }
    return api->rl_client_list_hosts(items, count);
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_connect(uint32_t port, const uint8_t *metadata, uint32_t size,
                                                             rl_client_connect_fn callback, void *user)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_connect ? api->rl_client_connect(port, metadata, size, callback, user) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_host_info(uint32_t clientId, runtime_host_info_t **out)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    if (!api || !api->rl_client_host_info)
    {
        if (out)
            *out = NULL;
        return RUNTIME_SDK_FALSE;
    }
    return api->rl_client_host_info(clientId, out);
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_close(uint32_t clientId)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_close ? api->rl_client_close(clientId) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_is_fast_channel(uint32_t clientId)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_is_fast_channel ? api->rl_client_is_fast_channel(clientId) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_is_in_sync_wait(void)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_is_in_sync_wait ? api->rl_client_is_in_sync_wait() : 0;
}

inline uint64_t RUNTIME_SDK_CALL rl_client_task(const runtime_task_options_t *options)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_task ? api->rl_client_task(options) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_sync_task(const runtime_task_options_t *options,
                                                               runtime_reply_buffer_t *out)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    if (!api || !api->rl_client_sync_task)
    {
        if (out)
        {
            out->reply = runtime_envelope_t();
            out->overflow = NULL;
        }
        return RUNTIME_SDK_FALSE;
    }
    return api->rl_client_sync_task(options, out);
}

inline uint64_t RUNTIME_SDK_CALL rl_client_async_task(const runtime_task_options_t *options,
                                                      runtime_task_callback_t callback, void *user)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_async_task ? api->rl_client_async_task(options, callback, user) : 0;
}

inline uint64_t RUNTIME_SDK_CALL rl_client_stream(const runtime_stream_options_t *options)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_stream ? api->rl_client_stream(options) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_sync_stream(const runtime_stream_options_t *options,
                                                                 runtime_envelope_t **out)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    if (!api || !api->rl_client_sync_stream)
    {
        if (out)
            *out = NULL;
        return RUNTIME_SDK_FALSE;
    }
    return api->rl_client_sync_stream(options, out);
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_async_stream(const runtime_stream_options_t *options,
                                                                  runtime_stream_callback_t callback, void *user)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_async_stream ? api->rl_client_async_stream(options, callback, user) : 0;
}

inline uint64_t RUNTIME_SDK_CALL rl_client_subscribe(const runtime_task_options_t *options)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_subscribe ? api->rl_client_subscribe(options) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_unsubscribe(const runtime_event_options_t *options)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_unsubscribe ? api->rl_client_unsubscribe(options) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_event(const runtime_event_options_t *options)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_event ? api->rl_client_event(options) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_sync_event(const runtime_event_options_t *options,
                                                                runtime_envelope_t **out)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    if (!api || !api->rl_client_sync_event)
    {
        if (out)
            *out = NULL;
        return RUNTIME_SDK_FALSE;
    }
    return api->rl_client_sync_event(options, out);
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_async_event(const runtime_event_options_t *options,
                                                                 runtime_event_callback_t callback, void *user)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_async_event ? api->rl_client_async_event(options, callback, user) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_reply(const runtime_reply_options_t *options)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_reply ? api->rl_client_reply(options) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_reply_error(const runtime_reply_options_t *options)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_reply_error ? api->rl_client_reply_error(options) : 0;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_cancel(const runtime_cancel_options_t *options)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    return api && api->rl_client_cancel ? api->rl_client_cancel(options) : 0;
}

inline void RUNTIME_SDK_CALL rl_client_free(const void *ptr)
{
    const rl_client_sdk_api_t *api = rl_client_sdk_detail::current_api();
    if (api && api->rl_client_free)
        api->rl_client_free(ptr);
}

namespace rl_client_sdk_loader
{
    /** 加载库，尚未选择 API 时自动绑定。打开第二个模块不会替换当前转发目标。 */
    inline rl_client_sdk_status_t open(rl_client_sdk_library_t *library, const char *path)
    {
        const rl_client_sdk_status_t status = rl_client_sdk_open(library, path);
        if (status == RL_CLIENT_OK && rl_client_sdk_detail::current_api() == NULL)
        {
            rl_client_sdk_set_api_ptr(&library->api);
        }
        return status;
    }

    /** 所属线程退出全部回调后再卸载。拒绝卸载时保留已绑定的 API。 */
    inline void close(rl_client_sdk_library_t *library)
    {
        rl_client_sdk_close(library);
        if (library != NULL && library->module == NULL && rl_client_sdk_detail::current_api() == &library->api)
        {
            rl_client_sdk_clear_api();
        }
    }

    /** 检查该 library 是否已加载，无需将它设为当前转发目标。 */
    inline runtime_sdk_bool_t is_loaded(const rl_client_sdk_library_t *library)
    {
        return rl_client_sdk_is_loaded(library);
    }
} // namespace rl_client_sdk_loader

#endif

#endif
