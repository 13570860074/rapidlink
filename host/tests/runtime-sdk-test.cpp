#include "runtime-sdk-cpp.h"
#include "runtime-sdk.hpp"
#include "envelope.h"
#include "../src/task-manager/task-wait-list.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static int failures = 0;
#define CHECK(condition) do { if (!(condition)) { ++failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)
struct Received { uint32_t client; runtime_envelope_t envelope; std::vector<uint8_t> payload; };
static std::vector<Received> received;
static runtime_sdk_library_t library = {};
static int callbackContext = 0;

static void RUNTIME_SDK_CALL callback(void *userData, uint32_t clientId, const runtime_envelope_t *envelope)
{
    CHECK(userData == &callbackContext);
    CHECK(envelope != NULL);
    Received item = {clientId, *envelope, {}};
    if (envelope->payloadLen)
    {
        item.payload.assign(envelope->payload, envelope->payload + envelope->payloadLen);
    }
    received.push_back(item);
}

static void RUNTIME_SDK_CALL countCallback(void *userData, uint32_t, const runtime_envelope_t *)
{
    ++*static_cast<int *>(userData);
}

static runtime_envelope_t envelope(uint64_t id, uint16_t type = RUNTIME_MESSAGE_REQUEST)
{
    runtime_envelope_t result = {};
    result.version = envelope_proto_version();
    result.type = type;
    result.ctrl = RUNTIME_CTRL_NONE;
    result.id = id;
    result.flag = 42U;
    return result;
}

/** 验证 32 字节小端定长信封线格式编解码与边界条件 */
static void checkWire()
{
    const uint8_t payload[] = {0, 255, 128};
    const uint8_t golden[] = {
        1, 0, 0, 0,
        RUNTIME_MESSAGE_REQUEST, 0,
        RUNTIME_CTRL_EXPECT_REPLY, 0,
        0x12, 0x34, 0x56, 0x78, 0x09, 0x00, 0x00, 0x00,
        0x34, 0x12, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00,
        0x98, 0xba, 0xdc, 0xfe,
        3, 0, 0, 0,
        0, 255, 128
    };
    runtime_envelope_t input = envelope(UINT64_C(0x0000000978563412));
    input.ctrl = RUNTIME_CTRL_EXPECT_REPLY;
    input.seq = UINT64_C(0x0000000500001234);
    input.flag = 0xfedcba98U;
    input.payload = payload;
    input.payloadLen = sizeof(payload);
    uint8_t *encoded = NULL;
    uint32_t written = 99;
    CHECK(envelope_encode(&input, encoded, &written));
    CHECK(written == sizeof(golden));
    uint8_t header[32] = {};
    CHECK(envelope_encode_header(&input, header, sizeof(header)) == sizeof(header));
    CHECK(std::memcmp(header, encoded, sizeof(header)) == 0);
    CHECK(std::memcmp(encoded, golden, sizeof(golden)) == 0);
    CHECK(envelope_payload_id(encoded, written) == UINT64_C(0x0000000978563412));
    CHECK(envelope_payload_seq(encoded, written) == UINT64_C(0x0000000500001234));
    runtime_envelope_t output = {};
    CHECK(envelope_decode(encoded, written, &output));
    CHECK(output.id == input.id && output.type == input.type && output.ctrl == input.ctrl &&
          output.seq == input.seq && output.flag == input.flag);
    CHECK(envelope_header_size(0U) == 32U);
    CHECK(envelope_header_size(input.version) == 32U);
    CHECK(output.payload == encoded + envelope_header_size(input.version));
    CHECK(output.payloadLen == sizeof(payload) && std::memcmp(output.payload, payload, sizeof(payload)) == 0);
    for (uint32_t len = 0; len < sizeof(golden); ++len)
    {
        CHECK(!envelope_decode(golden, len, &output));
    }
    CHECK(!envelope_decode(encoded, written + 1, &output));
    CHECK(output.id == 0 && output.payloadLen == 0 && output.payload == NULL);
    CHECK(!envelope_decode(encoded, written, NULL));
    delete[] encoded;
    encoded = NULL;
    CHECK(envelope_encode(&input, encoded, &written));
    CHECK(written == sizeof(golden));
    delete[] encoded;
    encoded = NULL;
    input.payloadLen = UINT32_MAX;
    CHECK(!envelope_encode(&input, encoded, &written));
    CHECK(envelope_encode_header(&input, header, sizeof(header)) == 0U);
}

/** 验证等待表的单帧匹配、按任务/连接批量取消及回调重入安全性 */
static void checkWaitTasks()
{
    runtime::FTaskWaitList waits;
    runtime_envelope_t frame = envelope(17, RUNTIME_MESSAGE_RESPONSE);
    int cancelled = 0;
    int replied = 0;
    auto cancel = [](void *data, uint32_t, const runtime_envelope_t *reply) {
        CHECK(reply == NULL);
        ++*static_cast<int *>(data);
    };
    auto complete = [](void *data, uint32_t, const runtime_envelope_t *reply) {
        CHECK(reply != NULL && reply->type == RUNTIME_MESSAGE_RESPONSE);
        ++*static_cast<int *>(data);
    };
    frame.seq = 1;
    waits.add(1, 10, frame, cancel, &cancelled);
    waits.add(2, 20, frame, complete, &replied);
    frame.seq = 2;
    waits.add(3, 10, frame, cancel, &cancelled);
    CHECK(waits.cancel(10, 17, 2));
    CHECK(!waits.cancel(10, 17, 2) && cancelled == 1);
    CHECK(!waits.reply(10, frame));
    CHECK(waits.cancel(10, 17) && cancelled == 2);
    frame.seq = 1;
    CHECK(waits.reply(20, frame) && replied == 1);
    CHECK(!waits.cancel(20));

    // 断开时先摘除整批等待项，重入添加的任务由下一轮清理。
    struct Reentrant
    {
        runtime::FTaskWaitList *waits;
        int count;
    } context = {&waits, 0};
    waits.add(4, 10, frame, [](void *data, uint32_t client, const runtime_envelope_t *reply) {
        CHECK(reply == NULL);
        auto *context = static_cast<Reentrant *>(data);
        CHECK(!context->waits->cancel(client));
        context->waits->add(6, client, envelope(31), countCallback, &context->count);
    }, &context);
    waits.add(5, 10, frame, cancel, &cancelled);
    CHECK(waits.cancel(10) && cancelled == 3);
    CHECK(context.count == 0);
    waits.clear();
    waits.clear();
    CHECK(context.count == 1);
}

/** 验证 C++ 面向对象封装 RuntimeHost 在动态加载函数表下的生命周期、本地宿主表与异常参数行为 */
static void checkOoHostLive()
{
    const runtime::RuntimeHost &rt = runtime::host();
    CHECK(rt.abiVersion() == RUNTIME_SDK_ABI_VERSION);
    CHECK(rt.envelopeVersion() == envelope_proto_version());
    CHECK(!rt.isInSyncWait());
    CHECK(rt.boundPort() > 0);

    CHECK(rt.setDomain("cpp-unit-domain"));
    CHECK(rt.setHostType("cpp-oo-host"));
    const uint8_t binaryMeta[] = {0x00, 0x7F, 0x80, 0xFE, 0xFF, 'R', 'L'};
    CHECK(rt.setHostData(binaryMeta, static_cast<uint32_t>(sizeof(binaryMeta))));

    runtime_host_info_t *hosts = NULL;
    uint32_t hostCount = 0U;
    CHECK(rt.listHosts(&hosts, &hostCount));
    CHECK(hostCount >= 1U && hosts != NULL);
    bool foundSelf = false;
    for (uint32_t i = 0U; i < hostCount; ++i)
    {
        if (hosts[i].hostPort == rt.boundPort() &&
            hosts[i].hostType != NULL &&
            std::strcmp(hosts[i].hostType, "cpp-oo-host") == 0 &&
            hosts[i].domain != NULL &&
            std::strcmp(hosts[i].domain, "cpp-unit-domain") == 0 &&
            hosts[i].hostDataLen == sizeof(binaryMeta) &&
            hosts[i].hostData != NULL &&
            std::memcmp(hosts[i].hostData, binaryMeta, sizeof(binaryMeta)) == 0)
        {
            foundSelf = true;
            break;
        }
    }
    CHECK(foundSelf);
    rt.free(hosts);

    // 清空自定义数据与恢复默认 domain
    CHECK(rt.setHostData(NULL, 0U));
    CHECK(!rt.setHostData(NULL, 4U));
    std::vector<uint8_t> oversized(300U * 1024U, 0x41U);
    CHECK(!rt.setHostData(oversized.data(), static_cast<uint32_t>(oversized.size())));
    CHECK(rt.setDomain(NULL));

    CHECK(rt.on(runtime::RuntimeCallbacks{}) == 0U);
    CHECK(rt.onOpen(nullptr) == 0U);
    const uint32_t singleId = rt.onOpen([](uint32_t) {});
    CHECK(singleId != 0U && rt.off(singleId));
    runtime::RuntimeCallbacks batchCbs;
    batchCbs.onTask = [](uint32_t, const runtime_envelope_t *) {};
    const uint32_t batchId = rt.on(std::move(batchCbs));
    CHECK(batchId != 0U && rt.off(batchId));

    runtime_event_item_t *items = NULL;
    uint32_t count = 99U;
    CHECK(rt.eventEnvelopes(0U, &items, &count));
    CHECK(items == NULL && count == 0U);
    CHECK(rt.eventCount(0U) == 0U);

    runtime_task_options_t badTask = {};
    CHECK(rt.taskSync(badTask) == NULL);
    CHECK(!rt.taskAsync(badTask, [](uint32_t, const runtime_envelope_t *) {}));
    runtime_stream_options_t badStream = {};
    CHECK(!rt.streamAsync(badStream, [](uint32_t, const runtime_envelope_t *) {}));
    runtime_event_options_t badEvent = {};
    CHECK(!rt.eventAsync(badEvent, [](uint32_t, const runtime_envelope_t *) {}));
}

int main(int argc, char **argv)
{
    checkWire();
    checkWaitTasks();
    if (argc == 1)
    {
        return failures == 0 ? 0 : 1;
    }
    if (argc != 4)
    {
        return 2;
    }
    CHECK(runtime_abi_version() == 0U);
    CHECK(runtime_init() == RUNTIME_SDK_FALSE);
    CHECK(runtime_sdk_loader::open(NULL, argv[1]) == RUNTIME_SDK_INVALID_ARGUMENT);
    CHECK(runtime_sdk_loader::open(&library, NULL) == RUNTIME_SDK_INVALID_ARGUMENT);
    CHECK(runtime_sdk_loader::open(&library, "no_such_runtime.dll") == RUNTIME_SDK_INVALID_STATE);
    CHECK(runtime_sdk_loader::open(&library, argv[2]) == RUNTIME_SDK_INVALID_STATE);
    CHECK(!runtime_sdk_loader::is_loaded(&library));
    CHECK(runtime_sdk_loader::open(&library, argv[3]) == RUNTIME_SDK_ABI_MISMATCH);
    CHECK(!runtime_sdk_loader::is_loaded(&library));
    if (runtime_sdk_loader::open(&library, argv[1]) != RUNTIME_SDK_OK)
    {
        return 3;
    }
    CHECK(runtime_sdk_loader::is_loaded(&library));
    CHECK(runtime_sdk_loader::open(&library, argv[1]) == RUNTIME_SDK_INVALID_STATE);
    CHECK(library.api.runtime_abi_version() == RUNTIME_SDK_ABI_VERSION);
    CHECK(runtime_abi_version() == RUNTIME_SDK_ABI_VERSION);
    CHECK(runtime_get_bound_port() == 0);
    CHECK(runtime_next_task_id() == 0);
    CHECK(runtime_envelope_version() == envelope_proto_version());
    CHECK(!runtime_set_host_type(NULL));
    CHECK(!runtime_list_hosts(NULL, NULL));
    CHECK(runtime_on(static_cast<const runtime_callbacks_t *>(NULL)) == 0U);
    CHECK(!runtime_off(0U));
    CHECK(runtime_set_host_type("runtime-sdk-test"));

    runtime_callbacks_t badCbs = {};
    CHECK(runtime_on(&badCbs) == 0U);
    badCbs.size = static_cast<uint32_t>(sizeof(badCbs));
    CHECK(runtime_on(&badCbs) == 0U);

    runtime_callbacks_t cbs = {};
    cbs.size = static_cast<uint32_t>(sizeof(cbs));
    cbs.userData = &callbackContext;
    cbs.onTask = callback;
    const uint32_t listener1 = runtime_on(&cbs);
    CHECK(listener1 != 0U);

    int disposeCount = 0;
    runtime_callbacks_t cbs2 = {};
    cbs2.size = static_cast<uint32_t>(sizeof(cbs2));
    cbs2.userData = &disposeCount;
    cbs2.onTask = countCallback;
    cbs2.onDispose = [](void *ud) { ++*static_cast<int *>(ud); };
    const uint32_t listener2 = runtime_on(&cbs2);
    CHECK(listener2 != 0U && listener2 != listener1);
    CHECK(runtime_off(listener2) == RUNTIME_SDK_TRUE);
    CHECK(disposeCount == 1);
    CHECK(runtime_off(listener2) == RUNTIME_SDK_FALSE);

    /** 验证 runtime_init_ex 参数校验与三种派发模式（PLATFORM / EXTERNAL / OWNED） */
    runtime_init_options_t badInit = {};
    CHECK(runtime_init_ex(&badInit) == RUNTIME_SDK_FALSE);
    badInit.size = static_cast<uint32_t>(sizeof(badInit));
    badInit.dispatchMode = 99U;
    CHECK(runtime_init_ex(&badInit) == RUNTIME_SDK_FALSE);
    CHECK(runtime_poll() == RUNTIME_SDK_FALSE);
    CHECK(runtime_run() == RUNTIME_SDK_FALSE);

    /** 1. EXTERNAL 模式：支持 onWakeup、domain、hostData 与动态端口绑定 */
    std::atomic<int> wakeupCount(0);
    const char *initMeta = "{\"doc\":\"part-01.step\"}";
    runtime_init_options_t externalInit = {};
    externalInit.size = static_cast<uint32_t>(sizeof(externalInit));
    externalInit.dispatchMode = RUNTIME_DISPATCH_EXTERNAL;
    externalInit.hostType = "runtime-sdk-test-external";
    externalInit.onWakeup = [](void *ud) {
        static_cast<std::atomic<int> *>(ud)->fetch_add(1, std::memory_order_relaxed);
    };
    externalInit.wakeupUserData = &wakeupCount;
    externalInit.domain = "ext-test-domain";
    externalInit.hostData = reinterpret_cast<const uint8_t *>(initMeta);
    externalInit.hostDataLen = static_cast<uint32_t>(std::strlen(initMeta));
    CHECK(runtime_init_ex(&externalInit) == RUNTIME_SDK_TRUE);
    CHECK(runtime_get_bound_port() > 0);
    CHECK(runtime_init_ex(&externalInit) == RUNTIME_SDK_TRUE);
    CHECK(runtime_run() == RUNTIME_SDK_FALSE);
    CHECK(runtime_poll() == RUNTIME_SDK_FALSE);
    runtime_init_options_t conflictInit = {};
    conflictInit.size = static_cast<uint32_t>(sizeof(conflictInit));
    conflictInit.dispatchMode = RUNTIME_DISPATCH_OWNED;
    CHECK(runtime_init_ex(&conflictInit) == RUNTIME_SDK_FALSE);
    runtime_destroy();
    CHECK(runtime_get_bound_port() == 0);

    /** 2. OWNED 模式：runtime_run 纯阻塞，跨线程 runtime_stop 立即唤醒退出 */
    runtime_init_options_t ownedInit = {};
    ownedInit.size = static_cast<uint32_t>(sizeof(ownedInit));
    ownedInit.dispatchMode = RUNTIME_DISPATCH_OWNED;
    ownedInit.hostType = "runtime-sdk-test-owned";
    CHECK(runtime_init_ex(&ownedInit) == RUNTIME_SDK_TRUE);
    CHECK(runtime_get_bound_port() > 0);
    CHECK(runtime_poll() == RUNTIME_SDK_FALSE);
    std::thread stopper([]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        runtime_stop();
    });
    CHECK(runtime_run() == RUNTIME_SDK_TRUE);
    stopper.join();
    runtime_destroy();

    /** 3. PLATFORM 模式（Windows / macOS 成功，Linux 显式返回 FALSE） */
#if defined(_WIN32) || defined(__APPLE__)
    CHECK(runtime_init() == RUNTIME_SDK_TRUE);
    CHECK(runtime_init() == RUNTIME_SDK_TRUE);
    CHECK(runtime_poll() == RUNTIME_SDK_FALSE);
    CHECK(runtime_run() == RUNTIME_SDK_FALSE);
#else
    CHECK(runtime_init() == RUNTIME_SDK_FALSE);
    CHECK(runtime_init_ex(&externalInit) == RUNTIME_SDK_TRUE);
#endif
    CHECK(runtime_is_in_sync_wait() == RUNTIME_SDK_FALSE);
    const uint64_t first = runtime_next_task_id();
    CHECK(first != 0ULL && (first % 2ULL) == 0ULL && runtime_next_task_id() == first + 2ULL);

    CHECK(!runtime_task(NULL));
    CHECK(!runtime_async_task(NULL, NULL, NULL));
    runtime_envelope_t *syncReply = reinterpret_cast<runtime_envelope_t *>(0x1);
    CHECK(!runtime_sync_task(NULL, &syncReply));
    CHECK(syncReply == NULL);
    CHECK(!runtime_sync_task(NULL, NULL));
    CHECK(!runtime_stream(NULL));
    CHECK(!runtime_async_stream(NULL, NULL, NULL));
    syncReply = reinterpret_cast<runtime_envelope_t *>(0x1);
    CHECK(!runtime_sync_stream(NULL, &syncReply));
    CHECK(syncReply == NULL);
    CHECK(!runtime_sync_stream(NULL, NULL));
    runtime_free(NULL);
    CHECK(!runtime_reply(NULL));
    CHECK(!runtime_cancel(NULL));
    CHECK(runtime_event_count(0U) == 0U);
    runtime_event_item_t *eventItems = NULL;
    uint32_t eventItemCount = 99U;
    CHECK(runtime_event_envelopes(0U, &eventItems, &eventItemCount) == RUNTIME_SDK_TRUE);
    CHECK(eventItems == NULL && eventItemCount == 0U);
    runtime_free(eventItems);
    CHECK(runtime_event(NULL) == RUNTIME_SDK_FALSE);
    CHECK(runtime_async_event(NULL, NULL, NULL) == RUNTIME_SDK_FALSE);
    syncReply = reinterpret_cast<runtime_envelope_t *>(0x1);
    CHECK(runtime_sync_event(NULL, &syncReply) == RUNTIME_SDK_FALSE);
    CHECK(syncReply == NULL);
    CHECK(runtime_sync_event(NULL, NULL) == RUNTIME_SDK_FALSE);

    runtime_reply_options_t replyOptions = {};
    replyOptions.clientId = 1U;
    replyOptions.taskId = 0U;
    CHECK(!runtime_reply(&replyOptions));

    checkOoHostLive();

    runtime_destroy();
    CHECK(runtime_get_bound_port() == 0);
    CHECK(runtime_next_task_id() == 0);
    runtime_sdk_loader::close(&library);
    CHECK(!runtime_sdk_loader::is_loaded(&library));
    CHECK(runtime_abi_version() == 0U);
    std::printf("runtime-sdk-test: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
