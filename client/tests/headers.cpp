#include "../loader/cpp/client-sdk-cpp.h"
#include "../include/client-sdk.hpp"
#ifdef RAPIDLINK_TEST_BOTH_HEADERS
#include "../../host/loader/cpp/runtime-sdk-cpp.h"
#include "../../host/include/runtime-sdk.hpp"
#endif

void rapidlink_check_adapter_headers(const runtime_task_options_t &task, runtime_reply_buffer_t &out)
{
    rapidlink::RuntimeClient().adapter(1).taskSync(task, out);
#ifdef RAPIDLINK_TEST_BOTH_HEADERS
    rapidlink::RuntimeHost().adapter(1).taskSync(task, out);
#endif
}
