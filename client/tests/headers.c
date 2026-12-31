#include "../loader/c/client-sdk-c.h"
#ifdef RAPIDLINK_TEST_BOTH_HEADERS
#include "../../host/loader/c/runtime-sdk-c.h"
#endif

void rapidlink_check_client_headers(rl_client_sdk_api_t *api, runtime_task_options_t *task, runtime_reply_buffer_t *out,
                                    runtime_task_callback_t callback)
{
    api->rl_client_sync_task(task, out);
    api->rl_client_async_task(task, callback, NULL);
}
