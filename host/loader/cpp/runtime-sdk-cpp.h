#ifndef RAPIDLINK_RUNTIME_SDK_CPP_H
#define RAPIDLINK_RUNTIME_SDK_CPP_H

#include "../c/runtime-sdk-c.h"

#if !defined(RUNTIME_SDK_BUILD)

namespace runtime_sdk_detail
{
    inline const runtime_sdk_api_t *&current_api()
    {
        static const runtime_sdk_api_t *instance = NULL;
        return instance;
    }
}

inline void runtime_sdk_set_api_ptr(const runtime_sdk_api_t *api)
{
    runtime_sdk_detail::current_api() = api;
}

inline void runtime_sdk_clear_api()
{
    runtime_sdk_detail::current_api() = NULL;
}

inline uint32_t RUNTIME_SDK_CALL runtime_abi_version(void)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_abi_version != NULL ? api->runtime_abi_version() : 0U;
}

inline uint32_t RUNTIME_SDK_CALL runtime_envelope_version(void)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_envelope_version != NULL ? api->runtime_envelope_version() : 0U;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init(const runtime_init_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_init != NULL ? api->runtime_init(options) : RUNTIME_SDK_FALSE;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init_external(const runtime_init_options_t *options, runtime_wakeup_callback_t onWakeup, void *userData)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_init_external != NULL ? api->runtime_init_external(options, onWakeup, userData) : RUNTIME_SDK_FALSE;
}

inline void RUNTIME_SDK_CALL runtime_destroy(void)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (api != NULL && api->runtime_destroy != NULL)
    {
        api->runtime_destroy();
    }
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_poll(void)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_poll != NULL ? api->runtime_poll() : RUNTIME_SDK_FALSE;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_is_in_sync_wait(void)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_is_in_sync_wait != NULL ? api->runtime_is_in_sync_wait() : RUNTIME_SDK_FALSE;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_host_info(runtime_host_info_t **outInfo)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (api == NULL || api->runtime_host_info == NULL)
    {
        if (outInfo != NULL)
            *outInfo = NULL;
        return RUNTIME_SDK_FALSE;
    }
    return api->runtime_host_info(outInfo);
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_list_hosts(runtime_host_info_t **outHosts, uint32_t *outCount)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (api == NULL || api->runtime_list_hosts == NULL)
    {
        if (outHosts != NULL)
            *outHosts = NULL;
        if (outCount != NULL)
            *outCount = 0U;
        return RUNTIME_SDK_FALSE;
    }
    return api->runtime_list_hosts(outHosts, outCount);
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_client_info(uint32_t clientId, runtime_client_info_t **outInfo)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (api == NULL || api->runtime_client_info == NULL)
    {
        if (outInfo != NULL)
            *outInfo = NULL;
        return RUNTIME_SDK_FALSE;
    }
    return api->runtime_client_info(clientId, outInfo);
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_list_clients(runtime_client_info_t **outClients, uint32_t *outCount)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (api == NULL || api->runtime_list_clients == NULL)
    {
        if (outClients != NULL)
            *outClients = NULL;
        if (outCount != NULL)
            *outCount = 0U;
        return RUNTIME_SDK_FALSE;
    }
    return api->runtime_list_clients(outClients, outCount);
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_close_client(uint32_t clientId)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_close_client != NULL ? api->runtime_close_client(clientId) : RUNTIME_SDK_FALSE;
}

inline uint32_t RUNTIME_SDK_CALL runtime_on(const runtime_callbacks_t *callbacks)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_on != NULL ? api->runtime_on(callbacks) : 0U;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_off(uint32_t listenerId)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_off != NULL ? api->runtime_off(listenerId) : RUNTIME_SDK_FALSE;
}

inline uint32_t RUNTIME_SDK_CALL runtime_event_count(uint32_t flag)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_event_count != NULL ? api->runtime_event_count(flag) : 0U;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_event_envelopes(uint32_t flag, runtime_event_item_t **outItems, uint32_t *outCount)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_event_envelopes != NULL ? api->runtime_event_envelopes(flag, outItems, outCount) : RUNTIME_SDK_FALSE;
}

inline uint64_t RUNTIME_SDK_CALL runtime_task(const runtime_task_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_task != NULL ? api->runtime_task(options) : 0ULL;
}

inline uint64_t RUNTIME_SDK_CALL runtime_stream(const runtime_stream_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_stream != NULL ? api->runtime_stream(options) : 0ULL;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_reply(const runtime_reply_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_reply != NULL ? api->runtime_reply(options) : RUNTIME_SDK_FALSE;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_reply_error(const runtime_reply_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_reply_error != NULL ? api->runtime_reply_error(options) : RUNTIME_SDK_FALSE;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_cancel(const runtime_cancel_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_cancel != NULL ? api->runtime_cancel(options) : RUNTIME_SDK_FALSE;
}

inline uint64_t RUNTIME_SDK_CALL runtime_async_task(const runtime_task_options_t *options, const runtime_task_callback_t *callback, void *userData)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_async_task != NULL ? api->runtime_async_task(options, callback, userData) : 0ULL;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_stream(const runtime_stream_options_t *options, const runtime_stream_callback_t *callback, void *userData)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_async_stream != NULL ? api->runtime_async_stream(options, callback, userData) : RUNTIME_SDK_FALSE;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_task(const runtime_task_options_t *options, runtime_envelope_t **outReply)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (api == NULL || api->runtime_sync_task == NULL)
    {
        if (outReply != NULL)
            *outReply = NULL;
        return RUNTIME_SDK_FALSE;
    }
    return api->runtime_sync_task(options, outReply);
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_stream(const runtime_stream_options_t *options, runtime_envelope_t **outReply)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (api == NULL || api->runtime_sync_stream == NULL)
    {
        if (outReply != NULL)
            *outReply = NULL;
        return RUNTIME_SDK_FALSE;
    }
    return api->runtime_sync_stream(options, outReply);
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_event(const runtime_event_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_event != NULL ? api->runtime_event(options) : RUNTIME_SDK_FALSE;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_event(const runtime_event_options_t *options, const runtime_event_callback_t *callback, void *userData)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_async_event != NULL ? api->runtime_async_event(options, callback, userData) : RUNTIME_SDK_FALSE;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_event(const runtime_event_options_t *options, runtime_envelope_t **outReply)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (api == NULL || api->runtime_sync_event == NULL)
    {
        if (outReply != NULL)
            *outReply = NULL;
        return RUNTIME_SDK_FALSE;
    }
    return api->runtime_sync_event(options, outReply);
}

inline void RUNTIME_SDK_CALL runtime_free(const void *ptr)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (api != NULL && api->runtime_free != NULL)
    {
        api->runtime_free(ptr);
    }
}

namespace runtime_sdk_loader
{
    inline runtime_sdk_status_t open(runtime_sdk_library_t *library, const char *path)
    {
        const runtime_sdk_status_t status = runtime_sdk_open(library, path);
        if (status == RUNTIME_SDK_OK && runtime_sdk_detail::current_api() == NULL)
        {
            runtime_sdk_set_api_ptr(&library->api);
        }
        return status;
    }

    /** 所属线程退出全部回调后再卸载。同步等待期间保留已绑定的 API。 */
    inline void close(runtime_sdk_library_t *library)
    {
        runtime_sdk_close(library);
        if (library != NULL && library->module == NULL && runtime_sdk_detail::current_api() == &library->api)
        {
            runtime_sdk_clear_api();
        }
    }

    inline runtime_sdk_bool_t is_loaded(const runtime_sdk_library_t *library)
    {
        return runtime_sdk_is_loaded(library);
    }
}

#endif

#endif
