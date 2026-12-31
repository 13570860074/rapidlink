/** 动态加载负向测试桩：用于构造缺失导出符号或 ABI 版本不匹配的测试动态库 */
#include "runtime-sdk.h"
extern "C"
{
RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_abi_version(void)
{
#ifdef RUNTIME_TEST_BAD_ABI
    return 0U;
#else
    return RUNTIME_SDK_ABI_VERSION;
#endif
}
RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_envelope_version(void)
{
#ifdef RUNTIME_TEST_BAD_ENVELOPE
    return 0U;
#else
    return RAPIDLINK_SDK_ENVELOPE_VERSION;
#endif
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_is_fast_channel(uint32_t)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init(const runtime_init_options_t *)
{
    return 0;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init_external(const runtime_init_options_t *,
                                                                             runtime_wakeup_callback_t, void *)
{
    return 0;
}
RUNTIME_SDK_EXPORT void RUNTIME_SDK_CALL runtime_destroy(void) {}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_try_destroy(void)
{
    return RUNTIME_SDK_TRUE;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_poll(void)
{
    return 0;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_is_in_sync_wait(void)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_host_info(runtime_host_info_t **)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_list_hosts(runtime_host_info_t **, uint32_t *)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_client_info(uint32_t, runtime_client_info_t **)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_list_clients(runtime_client_info_t **, uint32_t *)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_close_client(uint32_t)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_on(const runtime_callbacks_t *)
{
    return 0;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_off(uint32_t)
{
    return 0;
}
RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_event_count(uint32_t)
{
    return 0;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_event_envelopes(uint32_t, runtime_event_item_t **,
                                                                               uint32_t *)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_task(const runtime_task_options_t *)
{
    return 0;
}
RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_async_task(const runtime_task_options_t *, runtime_task_callback_t,
                                                                void *)
{
    return 0;
}
#ifndef RUNTIME_TEST_MISSING_EXPORTS
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_task(const runtime_task_options_t *,
                                                                         runtime_reply_buffer_t *)
{
    return RUNTIME_SDK_FALSE;
}
#endif
RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_stream(const runtime_stream_options_t *)
{
    return 0;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_stream(const runtime_stream_options_t *,
                                                                            runtime_stream_callback_t, void *)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_stream(const runtime_stream_options_t *,
                                                                           runtime_envelope_t **)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_reply(const runtime_reply_options_t *)
{
    return 0;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_reply_error(const runtime_reply_options_t *)
{
    return 0;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_cancel(const runtime_cancel_options_t *)
{
    return 0;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_event(const runtime_event_options_t *)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_event(const runtime_event_options_t *,
                                                                           runtime_event_callback_t, void *)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_event(const runtime_event_options_t *,
                                                                          runtime_envelope_t **)
{
    return RUNTIME_SDK_FALSE;
}
RUNTIME_SDK_EXPORT void RUNTIME_SDK_CALL runtime_free(const void *) {}
}
