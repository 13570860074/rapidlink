#include <stddef.h>
#pragma pack(push, 1)
#include "runtime-sdk.h"
struct caller_packed
{
    uint8_t tag;
    uint32_t value;
};
#pragma pack(pop)
#include "runtime-sdk-c.h"

/* 同时验证 C/C++03、包含方 pack 隔离和进程内 ABI 的跨位数布局 */
struct u64_align_probe
{
    uint8_t tag;
    uint64_t value;
};
#define RUNTIME_TEST_U64_ALIGN offsetof(struct u64_align_probe, value)

typedef char check_caller_pack[offsetof(struct caller_packed, value) == 1 ? 1 : -1];
typedef char check_envelope_type[offsetof(runtime_envelope_t, type) == 0 ? 1 : -1];
typedef char check_envelope_ctrl[offsetof(runtime_envelope_t, ctrl) == 2 ? 1 : -1];
typedef char check_envelope_id[offsetof(runtime_envelope_t, id) == RUNTIME_TEST_U64_ALIGN ? 1 : -1];
typedef char check_envelope_seq[offsetof(runtime_envelope_t, seq) == 8 + RUNTIME_TEST_U64_ALIGN ? 1 : -1];
typedef char check_envelope_flag[offsetof(runtime_envelope_t, flag) == 16 + RUNTIME_TEST_U64_ALIGN ? 1 : -1];
typedef char
    check_envelope_payloadLen[offsetof(runtime_envelope_t, payloadLen) == 20 + RUNTIME_TEST_U64_ALIGN ? 1 : -1];
typedef char check_envelope_payload[offsetof(runtime_envelope_t, payload) == 24 + RUNTIME_TEST_U64_ALIGN ? 1 : -1];
typedef char check_envelope_size[sizeof(runtime_envelope_t) == 24 + 2 * RUNTIME_TEST_U64_ALIGN ? 1 : -1];

typedef char check_task_client[offsetof(runtime_task_options_t, clientId) == 0 ? 1 : -1];
typedef char check_task_flag[offsetof(runtime_task_options_t, flag) == 4 ? 1 : -1];
typedef char check_task_length[offsetof(runtime_task_options_t, payloadLen) == 8 ? 1 : -1];
typedef char check_task_payload[offsetof(runtime_task_options_t, payload) == (sizeof(void *) == 8 ? 16 : 12) ? 1 : -1];
typedef char check_task_options_size[sizeof(runtime_task_options_t) == (sizeof(void *) == 8 ? 24 : 16) ? 1 : -1];

typedef char check_stream_client[offsetof(runtime_stream_options_t, clientId) == 0 ? 1 : -1];
typedef char check_stream_task[offsetof(runtime_stream_options_t, taskId) == RUNTIME_TEST_U64_ALIGN ? 1 : -1];
typedef char check_stream_flag[offsetof(runtime_stream_options_t, flag) == RUNTIME_TEST_U64_ALIGN + 8 ? 1 : -1];
typedef char check_stream_type[offsetof(runtime_stream_options_t, type) == RUNTIME_TEST_U64_ALIGN + 12 ? 1 : -1];
typedef char
    check_stream_length[offsetof(runtime_stream_options_t, payloadLen) == RUNTIME_TEST_U64_ALIGN + 16 ? 1 : -1];
typedef char check_stream_payload
    [offsetof(runtime_stream_options_t, payload) == (sizeof(void *) == 8 ? 32 : RUNTIME_TEST_U64_ALIGN + 20) ? 1 : -1];
typedef char check_stream_options_size
    [sizeof(runtime_stream_options_t) == (sizeof(void *) == 8 ? 40 : (RUNTIME_TEST_U64_ALIGN == 8 ? 32 : 28)) ? 1 : -1];

typedef char check_reply_client[offsetof(runtime_reply_options_t, clientId) == 0 ? 1 : -1];
typedef char check_reply_task[offsetof(runtime_reply_options_t, taskId) == RUNTIME_TEST_U64_ALIGN ? 1 : -1];
typedef char check_reply_seq[offsetof(runtime_reply_options_t, seq) == RUNTIME_TEST_U64_ALIGN + 8 ? 1 : -1];
typedef char check_reply_length[offsetof(runtime_reply_options_t, payloadLen) == RUNTIME_TEST_U64_ALIGN + 16 ? 1 : -1];
typedef char check_reply_payload
    [offsetof(runtime_reply_options_t, payload) == (sizeof(void *) == 8 ? 32 : RUNTIME_TEST_U64_ALIGN + 20) ? 1 : -1];
typedef char check_reply_options_size
    [sizeof(runtime_reply_options_t) == (sizeof(void *) == 8 ? 40 : (RUNTIME_TEST_U64_ALIGN == 8 ? 32 : 28)) ? 1 : -1];

typedef char check_cancel_client[offsetof(runtime_cancel_options_t, clientId) == 0 ? 1 : -1];
typedef char check_cancel_task[offsetof(runtime_cancel_options_t, taskId) == RUNTIME_TEST_U64_ALIGN ? 1 : -1];
typedef char check_cancel_seq[offsetof(runtime_cancel_options_t, seq) == RUNTIME_TEST_U64_ALIGN + 8 ? 1 : -1];
typedef char
    check_cancel_length[offsetof(runtime_cancel_options_t, payloadLen) == RUNTIME_TEST_U64_ALIGN + 16 ? 1 : -1];
typedef char check_cancel_payload
    [offsetof(runtime_cancel_options_t, payload) == (sizeof(void *) == 8 ? 32 : RUNTIME_TEST_U64_ALIGN + 20) ? 1 : -1];
typedef char check_cancel_options_size
    [sizeof(runtime_cancel_options_t) == (sizeof(void *) == 8 ? 40 : (RUNTIME_TEST_U64_ALIGN == 8 ? 32 : 28)) ? 1 : -1];

typedef char check_event_client[offsetof(runtime_event_options_t, clientId) == 0 ? 1 : -1];
typedef char check_event_id[offsetof(runtime_event_options_t, eventId) == RUNTIME_TEST_U64_ALIGN ? 1 : -1];
typedef char check_event_length[offsetof(runtime_event_options_t, payloadLen) == RUNTIME_TEST_U64_ALIGN + 8 ? 1 : -1];
typedef char check_event_payload
    [offsetof(runtime_event_options_t, payload) == (sizeof(void *) == 8 ? 24 : RUNTIME_TEST_U64_ALIGN + 12) ? 1 : -1];
typedef char check_event_options_size
    [sizeof(runtime_event_options_t) == (sizeof(void *) == 8 ? 32 : (RUNTIME_TEST_U64_ALIGN == 8 ? 24 : 20)) ? 1 : -1];

typedef char check_event_item_clientId[offsetof(runtime_event_item_t, clientId) == 0 ? 1 : -1];
typedef char check_event_item_type[offsetof(runtime_event_item_t, type) == 4 ? 1 : -1];
typedef char check_event_item_ctrl[offsetof(runtime_event_item_t, ctrl) == 6 ? 1 : -1];
typedef char check_event_item_id[offsetof(runtime_event_item_t, id) == 8 ? 1 : -1];
typedef char check_event_item_seq[offsetof(runtime_event_item_t, seq) == 16 ? 1 : -1];
typedef char check_event_item_flag[offsetof(runtime_event_item_t, flag) == 24 ? 1 : -1];
typedef char check_event_item_payloadLen[offsetof(runtime_event_item_t, payloadLen) == 28 ? 1 : -1];
typedef char check_event_item_payload[offsetof(runtime_event_item_t, payload) == 32 ? 1 : -1];
typedef char check_event_item_size
    [sizeof(runtime_event_item_t) == (sizeof(void *) == 8 || RUNTIME_TEST_U64_ALIGN == 8 ? 40 : 36) ? 1 : -1];

typedef char check_init_options_host[offsetof(runtime_init_options_t, hostType) == 0 ? 1 : -1];
typedef char
    check_init_options_metadata_size[offsetof(runtime_init_options_t, metadataSize) == sizeof(void *) ? 1 : -1];
typedef char check_init_options_metadata[offsetof(runtime_init_options_t, metadata) == sizeof(void *) * 2 ? 1 : -1];
typedef char check_init_options_size[sizeof(runtime_init_options_t) == sizeof(void *) * 3 ? 1 : -1];
typedef char check_wakeup_callback_size[sizeof(runtime_wakeup_callback_t) == sizeof(void *) ? 1 : -1];

typedef char check_host_info_port[offsetof(runtime_host_info_t, hostPort) == 0 ? 1 : -1];
typedef char check_host_info_pid[offsetof(runtime_host_info_t, processId) == 4 ? 1 : -1];
typedef char check_host_info_ver[offsetof(runtime_host_info_t, envelopeProtoVersion) == 8 ? 1 : -1];
typedef char check_host_info_type[offsetof(runtime_host_info_t, hostType) == (sizeof(void *) == 8 ? 16 : 12) ? 1 : -1];
typedef char
    check_host_info_metadata_size[offsetof(runtime_host_info_t, metadataSize) == (sizeof(void *) == 8 ? 24 : 16) ? 1
                                                                                                                 : -1];
typedef char
    check_host_info_metadata[offsetof(runtime_host_info_t, metadata) == (sizeof(void *) == 8 ? 32 : 20) ? 1 : -1];
typedef char check_host_info_size[sizeof(runtime_host_info_t) == (sizeof(void *) == 8 ? 40 : 24) ? 1 : -1];

typedef char check_client_info_id[offsetof(runtime_client_info_t, clientId) == 0 ? 1 : -1];
typedef char check_client_info_pid[offsetof(runtime_client_info_t, processId) == 4 ? 1 : -1];
typedef char check_client_info_ver[offsetof(runtime_client_info_t, envelopeProtoVersion) == 8 ? 1 : -1];
typedef char check_client_info_metadata_size[offsetof(runtime_client_info_t, metadataSize) == 12 ? 1 : -1];
typedef char check_client_info_metadata[offsetof(runtime_client_info_t, metadata) == 16 ? 1 : -1];
typedef char check_client_info_size[sizeof(runtime_client_info_t) == (sizeof(void *) == 8 ? 24 : 20) ? 1 : -1];

typedef char check_callbacks_size_field[offsetof(runtime_callbacks_t, size) == 0 ? 1 : -1];
typedef char check_callbacks_user_data[offsetof(runtime_callbacks_t, userData) == sizeof(void *) ? 1 : -1];
typedef char check_callbacks_on_dispose[offsetof(runtime_callbacks_t, onDispose) == sizeof(void *) * 9 ? 1 : -1];
typedef char check_callbacks_size[sizeof(runtime_callbacks_t) == sizeof(void *) * 10 ? 1 : -1];
typedef char check_task_callback_size[sizeof(runtime_task_callback_t) == sizeof(void *) ? 1 : -1];
typedef char check_stream_callback_size[sizeof(runtime_stream_callback_t) == sizeof(void *) ? 1 : -1];
typedef char check_event_callback_size[sizeof(runtime_event_callback_t) == sizeof(void *) ? 1 : -1];

/* C 和 C++ 加载器对同步回复缓冲区使用同一个函数签名。 */
void runtime_sdk_sync_check(runtime_sdk_api_t *api, const runtime_task_options_t *options, runtime_reply_buffer_t *out)
{
    api->runtime_sync_task(options, out);
}

/* 异步任务、流和事件均直接传递函数指针。 */
void runtime_sdk_callback_check(runtime_sdk_api_t *api, runtime_task_callback_t fn)
{
    api->runtime_async_task(NULL, fn, NULL);
    api->runtime_async_stream(NULL, fn, NULL);
    api->runtime_async_event(NULL, fn, NULL);
}

int runtime_sdk_header_check(void)
{
    runtime_init_options_t initOptions;
    runtime_host_info_t hostInfo;
    runtime_client_info_t clientInfo;
    runtime_task_options_t options;
    runtime_stream_options_t stream;
    runtime_reply_options_t reply;
    runtime_cancel_options_t cancel;
    runtime_envelope_t envelope;
    memset(&initOptions, 0, sizeof(initOptions));
    memset(&hostInfo, 0, sizeof(hostInfo));
    memset(&clientInfo, 0, sizeof(clientInfo));
    memset(&options, 0, sizeof(options));
    memset(&stream, 0, sizeof(stream));
    memset(&reply, 0, sizeof(reply));
    memset(&cancel, 0, sizeof(cancel));
    memset(&envelope, 0, sizeof(envelope));
    return (int)envelope.type;
}
