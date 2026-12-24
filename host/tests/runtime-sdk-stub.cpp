/** 动态加载负向测试桩：用于构造缺失导出符号或 ABI 版本不匹配的测试动态库 */
#include "runtime-sdk.h"
extern "C"
{
    RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_abi_version(void) { return RUNTIME_SDK_ABI_VERSION + 1; }
#ifndef RUNTIME_TEST_MISSING_EXPORTS
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init(void) { return 0; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init_ex(const runtime_init_options_t *) { return 0; }
    RUNTIME_SDK_EXPORT void RUNTIME_SDK_CALL runtime_destroy(void) {}
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_poll(void) { return 0; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_run(void) { return 0; }
    RUNTIME_SDK_EXPORT void RUNTIME_SDK_CALL runtime_stop(void) {}
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_is_in_sync_wait(void) { return RUNTIME_SDK_FALSE; }
    RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_envelope_version(void) { return 0; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_set_host_type(const char *) { return 0; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_set_domain(const char *) { return 0; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_set_host_data(const uint8_t *, uint32_t) { return 0; }
    RUNTIME_SDK_EXPORT int32_t RUNTIME_SDK_CALL runtime_get_bound_port(void) { return 0; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_list_hosts(runtime_host_info_t **, uint32_t *) { return RUNTIME_SDK_FALSE; }
    RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_on(const runtime_callbacks_t *) { return 0; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_off(uint32_t) { return 0; }
    RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_event_count(uint32_t) { return 0; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_event_envelopes(uint32_t, runtime_event_item_t **, uint32_t *) { return RUNTIME_SDK_FALSE; }
    RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_next_task_id(void) { return 0; }
    RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_task(const runtime_task_options_t *) { return 0; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_task(const runtime_task_options_t *, const runtime_task_callback_t *, void *) { return RUNTIME_SDK_FALSE; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_task(const runtime_task_options_t *, runtime_envelope_t **) { return RUNTIME_SDK_FALSE; }
    RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_stream(const runtime_stream_options_t *) { return 0; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_stream(const runtime_stream_options_t *, const runtime_stream_callback_t *, void *) { return RUNTIME_SDK_FALSE; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_stream(const runtime_stream_options_t *, runtime_envelope_t **) { return RUNTIME_SDK_FALSE; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_reply(const runtime_reply_options_t *) { return 0; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_cancel(const runtime_cancel_options_t *) { return 0; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_event(const runtime_event_options_t *) { return RUNTIME_SDK_FALSE; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_event(const runtime_event_options_t *, const runtime_event_callback_t *, void *) { return RUNTIME_SDK_FALSE; }
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_event(const runtime_event_options_t *, runtime_envelope_t **) { return RUNTIME_SDK_FALSE; }
    RUNTIME_SDK_EXPORT void RUNTIME_SDK_CALL runtime_free(const void *) {}
#endif
}
