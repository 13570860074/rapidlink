// 仅依赖 Client SDK。独立构建也要验证未绑定、缺少导出和未初始化三种失败路径。
#include "../loader/cpp/client-sdk-cpp.h"
#include "../include/client-sdk.hpp"
#include <cstdio>

#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            std::fprintf(stderr, "Failed at %d: %s\n", __LINE__, #condition);                                          \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)

static int checkFailure()
{
    runtime_envelope_t previous = {};
    runtime_envelope_t *reply = &previous;
    CHECK(!rl_client_sync_task(NULL, NULL));
    CHECK(!rl_client_sync_stream(NULL, &reply) && !reply);
    reply = &previous;
    CHECK(!rl_client_sync_event(NULL, &reply) && !reply);

    uint8_t data[8] = {};
    runtime_reply_buffer_t out = {};
    out.data = data;
    out.capacity = sizeof(data);
    out.overflow = &previous;
    out.reply.id = 7;
    CHECK(!rl_client_sync_task(NULL, &out));
    CHECK(!out.overflow && !out.reply.id && out.data == data && out.capacity == sizeof(data));

    runtime_host_info_t record = {};
    runtime_host_info_t *item = &record;
    CHECK(!rl_client_host_info(1, &item) && !item);
    item = &record;
    uint32_t count = 7;
    CHECK(!rl_client_list_hosts(NULL, &count) && !count);
    CHECK(!rl_client_list_hosts(&item, NULL) && !item);
    return 0;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    CHECK(checkFailure() == 0);
    rl_client_sdk_api_t empty = {};
    rl_client_sdk_set_api_ptr(&empty);
    CHECK(checkFailure() == 0);
    rl_client_sdk_clear_api();
    rl_client_sdk_library_t library = {};
    CHECK(rl_client_sdk_loader::open(&library, argv[1]) == RL_CLIENT_OK);
    CHECK(rl_client_abi_version() == RL_CLIENT_ABI_VERSION);
    CHECK(rl_client_envelope_version() == RAPIDLINK_SDK_ENVELOPE_VERSION);
    CHECK(checkFailure() == 0);
    rl_client_sdk_loader::close(&library);
    CHECK(!rl_client_sdk_loader::is_loaded(&library));
    CHECK(checkFailure() == 0);
    return 0;
}
