#ifndef RAPIDLINK_RUNTIME_SDK_CPP_H
#define RAPIDLINK_RUNTIME_SDK_CPP_H

#include "../c/runtime-sdk-c.h"

#if !defined(RUNTIME_SDK_BUILD)

namespace runtime_sdk_detail
{
    /** C++ 转发函数共用的当前 API 指针。表的存储由调用方或已加载的 library 持有。 */
    inline const runtime_sdk_api_t *&current_api()
    {
        static const runtime_sdk_api_t *instance = NULL;
        return instance;
    }
} // namespace runtime_sdk_detail

/** 选择后续转发的目标。切换前须用原库释放其分配的结果，并结束正在执行的调用。 */
inline void runtime_sdk_set_api_ptr(const runtime_sdk_api_t *api)
{
    runtime_sdk_detail::current_api() = api;
}

/** 解除当前 API 绑定，模块仍由持有 library 的调用方管理。 */
inline void runtime_sdk_clear_api()
{
    runtime_sdk_detail::current_api() = NULL;
}

/** 查询当前库的 C ABI 版本，未绑定时返回 0。 */
inline uint32_t RUNTIME_SDK_CALL runtime_abi_version(void)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_abi_version != NULL ? api->runtime_abi_version() : 0U;
}

/** 查询通信协议版本，未绑定时返回 0。 */
inline uint32_t RUNTIME_SDK_CALL runtime_envelope_version(void)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_envelope_version != NULL ? api->runtime_envelope_version() : 0U;
}

/** 在宿主主线程启动服务，由平台事件循环派发就绪工作。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init(const runtime_init_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_init != NULL ? api->runtime_init(options) : RUNTIME_SDK_FALSE;
}

/** 由宿主接管事件循环。唤醒回调可来自后台线程，应通知初始化线程调用 runtime_poll。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init_external(const runtime_init_options_t *options,
                                                                 runtime_wakeup_callback_t onWakeup, void *userData)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_init_external != NULL ? api->runtime_init_external(options, onWakeup, userData)
                                                             : RUNTIME_SDK_FALSE;
}

/** 请求停止当前服务。若在业务回调内调用，资源释放会推迟到最外层退出。 */
inline void RUNTIME_SDK_CALL runtime_destroy(void)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (api != NULL && api->runtime_destroy != NULL)
    {
        api->runtime_destroy();
    }
}

/** 在初始化线程处理一轮就绪工作，返回本轮是否有活动。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_poll(void)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_poll != NULL ? api->runtime_poll() : RUNTIME_SDK_FALSE;
}

/** 查询是否处于同步等待，重入时需要在当前处理器返回前回复。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_is_in_sync_wait(void)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_is_in_sync_wait != NULL ? api->runtime_is_in_sync_wait() : RUNTIME_SDK_FALSE;
}

/** 获取当前宿主的身份快照，非空输出由调用者用 runtime_free 释放。 */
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

/** 获取本机在线宿主数组，使用 outCount 遍历，最后对数组首地址调用一次 runtime_free。 */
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

/** 查询指定连接的身份，onClose 返回前仍可读取。非空结果由 runtime_free 释放。 */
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

/** 枚举已握手且未进入关闭流程的连接。返回的数组整体交给 runtime_free 释放。 */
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

/** 请求关闭指定连接，清理完成后通过监听器通知断开。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_close_client(uint32_t clientId)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_close_client != NULL ? api->runtime_close_client(clientId) : RUNTIME_SDK_FALSE;
}

/** 一次注册一组回调。返回值为监听 ID，0 表示注册失败。 */
inline uint32_t RUNTIME_SDK_CALL runtime_on(const runtime_callbacks_t *callbacks)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_on != NULL ? api->runtime_on(callbacks) : 0U;
}

/** 按监听 ID 移除整组回调，已取得快照的派发仍可完成。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_off(uint32_t listenerId)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_off != NULL ? api->runtime_off(listenerId) : RUNTIME_SDK_FALSE;
}

/** 按事件标志统计活跃订阅，传入 0 查询全部。 */
inline uint32_t RUNTIME_SDK_CALL runtime_event_count(uint32_t flag)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_event_count != NULL ? api->runtime_event_count(flag) : 0U;
}

/** 读取订阅快照及过滤载荷，使用后将数组首地址传给 runtime_free。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_event_envelopes(uint32_t flag, runtime_event_item_t **outItems,
                                                                   uint32_t *outCount)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (!api || !api->runtime_event_envelopes)
    {
        if (outItems)
            *outItems = NULL;
        if (outCount)
            *outCount = 0;
        return RUNTIME_SDK_FALSE;
    }
    return api->runtime_event_envelopes(flag, outItems, outCount);
}

/** 向客户端提交单向任务，返回分配的任务 ID，失败返回 0。 */
inline uint64_t RUNTIME_SDK_CALL runtime_task(const runtime_task_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_task != NULL ? api->runtime_task(options) : static_cast<uint64_t>(0);
}

/** 单向发送流帧。打开时可自动分配流 ID，后续帧和结束帧复用该 ID。 */
inline uint64_t RUNTIME_SDK_CALL runtime_stream(const runtime_stream_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_stream != NULL ? api->runtime_stream(options) : static_cast<uint64_t>(0);
}

/** 按原连接、任务 ID 和帧序号回复一次，重复回复会失败。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_reply(const runtime_reply_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_reply != NULL ? api->runtime_reply(options) : RUNTIME_SDK_FALSE;
}

/** 发送错误回复并消耗同一次回复资格，调用方可在载荷中说明失败原因。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_reply_error(const runtime_reply_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_reply_error != NULL ? api->runtime_reply_error(options) : RUNTIME_SDK_FALSE;
}

/** 取消指定 ID 的调用，非零 seq 只针对一帧。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_cancel(const runtime_cancel_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_cancel != NULL ? api->runtime_cancel(options) : RUNTIME_SDK_FALSE;
}

/** 异步提交任务，成功返回可用于取消的任务 ID。提交失败不登记回调。 */
inline uint64_t RUNTIME_SDK_CALL runtime_async_task(const runtime_task_options_t *options,
                                                    runtime_task_callback_t callback, void *userData)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_async_task != NULL ? api->runtime_async_task(options, callback, userData)
                                                          : static_cast<uint64_t>(0);
}

/** 请求对端确认这一帧，回调通过原始 userData 关联提交时的上下文。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_stream(const runtime_stream_options_t *options,
                                                                runtime_stream_callback_t callback, void *userData)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_async_stream != NULL ? api->runtime_async_stream(options, callback, userData)
                                                            : RUNTIME_SDK_FALSE;
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_task(const runtime_task_options_t *options,
                                                             runtime_reply_buffer_t *out)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (!api || !api->runtime_sync_task)
    {
        if (out)
        {
            out->reply = runtime_envelope_t();
            out->overflow = NULL;
        }
        return RUNTIME_SDK_FALSE;
    }
    return api->runtime_sync_task(options, out);
}

/** 在主线程等待指定流帧的回复，其他序号的回复不会结束本次等待。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_stream(const runtime_stream_options_t *options,
                                                               runtime_envelope_t **outReply)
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

/** 向已登记的订阅单向发送事件，目标由 clientId 和 eventId 一起确定。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_event(const runtime_event_options_t *options)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_event != NULL ? api->runtime_event(options) : RUNTIME_SDK_FALSE;
}

/** 异步触发一次事件并请求回执，返回值表示本次触发是否提交成功。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_event(const runtime_event_options_t *options,
                                                               runtime_event_callback_t callback, void *userData)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api != NULL && api->runtime_async_event != NULL ? api->runtime_async_event(options, callback, userData)
                                                           : RUNTIME_SDK_FALSE;
}

/** 同步等待本次事件触发的回复，使用 runtime_free 释放非空结果。 */
inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_event(const runtime_event_options_t *options,
                                                              runtime_envelope_t **outReply)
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

/** 使用分配该结果的运行库释放内存，必须在解除绑定或卸载模块前调用。 */
inline void RUNTIME_SDK_CALL runtime_free(const void *ptr)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    if (api != NULL && api->runtime_free != NULL)
    {
        api->runtime_free(ptr);
    }
}

inline runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_is_fast_channel(uint32_t clientId)
{
    const runtime_sdk_api_t *api = runtime_sdk_detail::current_api();
    return api && api->runtime_is_fast_channel ? api->runtime_is_fast_channel(clientId) : RUNTIME_SDK_FALSE;
}

namespace runtime_sdk_loader
{
    /** 加载库，尚未选择 API 时自动绑定。打开第二个模块不会替换当前转发目标。 */
    inline runtime_sdk_status_t open(runtime_sdk_library_t *library, const char *path)
    {
        const runtime_sdk_status_t status = runtime_sdk_open(library, path);
        if (status == RUNTIME_SDK_OK && runtime_sdk_detail::current_api() == NULL)
        {
            runtime_sdk_set_api_ptr(&library->api);
        }
        return status;
    }

    /** 所属线程退出全部回调后再卸载。拒绝卸载时保留已绑定的 API。 */
    inline void close(runtime_sdk_library_t *library)
    {
        runtime_sdk_close(library);
        if (library != NULL && library->module == NULL && runtime_sdk_detail::current_api() == &library->api)
        {
            runtime_sdk_clear_api();
        }
    }

    /** 检查该 library 是否已加载，无需将它设为当前转发目标。 */
    inline runtime_sdk_bool_t is_loaded(const runtime_sdk_library_t *library)
    {
        return runtime_sdk_is_loaded(library);
    }
} // namespace runtime_sdk_loader

#endif

#endif
