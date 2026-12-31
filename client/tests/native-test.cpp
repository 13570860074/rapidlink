// 两个独立主循环通过真实 WebSocket 握手并升级共享内存，测试双端 C ABI 和 C++ 动态加载器。
#include "../loader/cpp/client-sdk-cpp.h"
#include "../include/client-sdk.hpp"
#include "../../host/loader/cpp/runtime-sdk-cpp.h"
#include "../../host/include/runtime-sdk.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#define CHECK(test)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(test))                                                                                                   \
        {                                                                                                              \
            std::fprintf(stderr, "check failed at %d: %s\n", __LINE__, #test);                                         \
            std::abort();                                                                                              \
        }                                                                                                              \
    } while (0)
using namespace rapidlink;

struct Signal
{
    bool ready = false;
    std::mutex mutex;
    std::condition_variable cv;
    static void RUNTIME_SDK_CALL wake(void *ptr)
    {
        Signal &self = *static_cast<Signal *>(ptr);
        std::lock_guard<std::mutex> lock(self.mutex);
        self.ready = true;
        self.cv.notify_one();
    }
    void wait()
    {
        std::unique_lock<std::mutex> lock(mutex);
        CHECK(cv.wait_for(lock, std::chrono::seconds(5), [this] { return ready; }));
        ready = false;
    }
};

static RuntimeHost hostApi;
static RuntimeClient client;
static Signal hostSignal, clientSignal;
static std::atomic<bool> stop{false};
static std::atomic<int> port{0};
static uint32_t connected;
static int closed, replies, cancelled;
static std::atomic<unsigned> largeCalls{0};
static void RUNTIME_SDK_CALL echo(void *, uint32_t id, const runtime_envelope_t *msg)
{
    auto adapter = hostApi.adapter(id);
    // 断连清理时也会派发尚未退订的事件 End，此时通道已失效。
    CHECK((msg->ctrl & RUNTIME_CTRL_END) || adapter.isFastChannel());
    CHECK(msg->id & 1);
    if (msg->flag == 5)
    {
        ++largeCalls;
    }
    if (msg->flag == 9)
    {
        return; // 延迟至取消或断连
    }
    if (msg->flag == 31)
    {
        uint32_t count = 0;
        runtime_event_item_t *items = nullptr;
        CHECK(hostApi.eventEnvelopes(30, &items, &count));
        uint8_t result[] = {static_cast<uint8_t>(count), 0};
        if (count == 1)
        {
            runtime_event_options_t event = {0, items[0].id, 1, result};
            auto *reply = adapter.eventSync(event);
            CHECK(reply && !reply->ctrl && reply->payloadLen == 1);
            result[1] = reply->payload[0];
            adapter.free(reply);
        }
        hostApi.free(items);
        CHECK(adapter.reply({0, msg->id, msg->seq, sizeof(result), result}));
        return;
    }
    if (msg->flag == 2)
    {
        uint8_t bytes[8];
        runtime_reply_buffer_t output = {};
        output.data = bytes;
        output.capacity = sizeof(bytes);
        runtime_task_options_t nested = {0, 3, msg->payloadLen, msg->payload};
        CHECK(adapter.taskSync(nested, output));
        CHECK(!output.overflow && output.reply.payload == bytes && !output.reply.ctrl);
        CHECK(!std::memcmp(bytes, msg->payload, msg->payloadLen));
    }
    if (msg->ctrl & RUNTIME_CTRL_EXPECT_REPLY)
    {
        runtime_reply_options_t reply = {0, msg->id, msg->seq, msg->payloadLen, msg->payload};
        CHECK(adapter.reply(reply));
        CHECK(!adapter.reply(reply));
    }
}

static void RUNTIME_SDK_CALL notify(void *user, uint32_t id, const runtime_envelope_t *msg)
{
    CHECK(id == connected && msg->payloadLen == 1 && msg->payload[0] == 1);
    auto &calls = *static_cast<uint8_t *>(user);
    ++calls;
    client.adapter(id).reply({0, msg->id, msg->seq, 1, &calls});
}

static void serve()
{
    runtime_callbacks_t cb = {};
    cb.size = sizeof(cb);
    cb.onTask = cb.onStream = cb.onEvent = echo;
    CHECK(hostApi.initExternal(Signal::wake, &hostSignal));
    CHECK(hostApi.on(cb));
    auto *info = hostApi.hostInfo();
    CHECK(info);
    port = info->hostPort;
    hostApi.free(info);
    Signal::wake(&clientSignal);
    while (!stop)
    {
        while (hostApi.poll())
        {
        }
        if (!stop)
        {
            hostSignal.wait();
        }
    }
    hostApi.destroy();
}

static void RUNTIME_SDK_CALL reverseCall(void *, uint32_t id, const runtime_envelope_t *msg)
{
    auto a = client.adapter(id);
    CHECK(a.isWaitingSync() && !(msg->id & 1));
    runtime_task_options_t call = {0, 4, msg->payloadLen, msg->payload};
    auto *inner = a.taskSync(call);
    CHECK(inner && !inner->ctrl && inner->payloadLen == msg->payloadLen);
    runtime_reply_options_t reply = {0, msg->id, msg->seq, inner->payloadLen, inner->payload};
    CHECK(a.reply(reply));
    CHECK(!a.reply(reply));
    a.free(inner);
}

static void RUNTIME_SDK_CALL complete(void *, uint32_t, const runtime_envelope_t *msg)
{
    if (msg)
    {
        ++replies;
    }
    else
    {
        ++cancelled;
    }
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    runtime_sdk_library_t h = {};
    rl_client_sdk_library_t c = {};
    CHECK(runtime_sdk_loader::open(&h, argv[1]) == RUNTIME_SDK_OK);
    CHECK(rl_client_sdk_loader::open(&c, argv[2]) == RL_CLIENT_OK);
    CHECK(client.abiVersion() == RL_CLIENT_ABI_VERSION && client.envelopeVersion() == 1);

    // 两端尚未初始化时也要清空上一次回复的元数据，并保留接收缓冲区。
    runtime_task_options_t inactive = {};
    uint8_t scratch[4];
    runtime_reply_buffer_t output = {scratch, sizeof(scratch), {}, nullptr};
    for (auto syncTask : {h.api.runtime_sync_task, c.api.rl_client_sync_task})
    {
        output.reply.payload = scratch;
        output.reply.payloadLen = sizeof(scratch);
        CHECK(syncTask && !syncTask(&inactive, &output));
        CHECK(!output.reply.payload && !output.reply.payloadLen && !output.overflow);
        CHECK(output.data == scratch && output.capacity == sizeof(scratch));
    }

    std::thread hostThread(serve);
    clientSignal.wait();
    CHECK(client.initExternal(Signal::wake, &clientSignal));
    std::thread other([] {
        CHECK(!client.initExternal());
        CHECK(!client.poll());
        CHECK(!rl_client_try_destroy());
    });
    other.join();
    runtime_callbacks_t cb = {};
    cb.size = sizeof(cb);
    cb.onTask = reverseCall;
    cb.onClose = [](void *, uint32_t) { ++closed; };
    CHECK(client.on(cb));
    CHECK(client.connect(port.load(), [](void *, uint32_t id) {
        CHECK(id);
        connected = id;
    }));
    while (!connected)
    {
        clientSignal.wait();
        while (client.poll())
        {
        }
    }
    auto a = client.adapter(connected);
    CHECK(a.isFastChannel());
    auto *info = client.hostInfo(connected);
    CHECK(info && info->hostPort == port);
    client.free(info);

    uint8_t data[] = {3, 0, 5, 8};
    runtime_task_options_t req = {0, 2, sizeof(data), data};
    uint8_t bytes[4];
    runtime_reply_buffer_t out = {};
    out.data = bytes;
    out.capacity = sizeof(bytes);
    CHECK(a.taskSync(req, out));
    CHECK(!out.overflow && out.reply.payload == bytes && !std::memcmp(data, bytes, sizeof(data)));
    CHECK(!a.isWaitingSync());

    // 调用方不提供存储时，即使载荷为空，也可以独立持有完整的回复头。
    runtime_task_options_t empty = {connected, 1, 0, nullptr};
    runtime_reply_buffer_t independent = {};
    CHECK(c.api.rl_client_sync_task(&empty, &independent));
    CHECK(independent.overflow && independent.reply.id && !independent.reply.payloadLen && !independent.reply.payload);
    client.free(independent.overflow);
    auto *emptyResult = a.taskSync(empty);
    CHECK(emptyResult && emptyResult->id && !emptyResult->payloadLen);
    a.free(emptyResult);
    CHECK(c.api.rl_client_sync_task(&empty, nullptr));
    CHECK(a.taskSync(empty, out) && !out.overflow && !out.reply.payloadLen);
    runtime_reply_buffer_t invalid = {};
    invalid.capacity = sizeof(bytes);
    CHECK(!a.taskSync(req, invalid) && !invalid.reply.id && !invalid.overflow);

    std::vector<uint8_t> large(1024 * 1024 + 123, 42);
    runtime_task_options_t big = {0, 5, static_cast<uint32_t>(large.size()), large.data()};
    CHECK(a.taskSync(big, out));
    CHECK(out.overflow && out.reply.payloadLen == large.size() &&
          !std::memcmp(out.reply.payload, large.data(), large.size()));
    CHECK(largeCalls == 1 && out.data == bytes && out.capacity == sizeof(bytes));
    CHECK(!std::memcmp(data, bytes, sizeof(bytes)));
    a.free(out.overflow);
    req.flag = 1;
    CHECK(a.taskSync(req, out) && !out.overflow && out.reply.payload == bytes);
    CHECK(a.taskAsync(req, complete));
    while (!replies)
    {
        if (!client.poll())
        {
            clientSignal.wait();
        }
    }
    runtime_stream_options_t stream = {0, 0, 7, RUNTIME_STREAM_OPEN, sizeof(data), data};
    auto *result = a.streamSync(stream);
    CHECK(result && result->seq && result->payloadLen == sizeof(data));
    a.free(result);
    runtime_event_options_t event = {0, a.subscribe(req), sizeof(data), data};
    CHECK(event.eventId);
    result = a.eventSync(event);
    CHECK(result && result->seq && result->payloadLen == sizeof(data));
    a.free(result);
    CHECK(a.unsubscribe(event));
    CHECK(!a.unsubscribe(event));
    runtime_task_options_t filter = {0, 30, sizeof(data), data};
    uint8_t calls = 0;
    const auto first = a.subscribe(filter, notify, &calls);
    const auto second = client.adapter(connected).subscribe(filter, notify, &calls);
    CHECK(first && second && first != second);
    auto probe = [&](uint8_t count, uint8_t value) {
        auto *reply = a.taskSync({0, 31, 0, nullptr});
        CHECK(reply && reply->payloadLen == 2 && reply->payload[0] == count && reply->payload[1] == value);
        a.free(reply);
    };
    probe(1, 1);
    CHECK(calls == 2 && a.unsubscribe(first) && !a.unsubscribe(first));
    probe(1, 3);
    ++data[0];
    CHECK(a.subscribe(filter, notify, &calls));
    probe(2, 0);
    CHECK(a.unsubscribe(notify) && !a.unsubscribe(second));
    probe(0, 0);
    const auto remaining = a.subscribe(filter, notify, &calls);
    CHECK(remaining);
    req.flag = 9;
    runtime_cancel_options_t cancel = {0, a.taskAsync(req, complete), 0, 0, nullptr};
    CHECK(cancel.taskId && a.cancel(cancel));
    CHECK(a.taskAsync(req, complete));
    CHECK(a.close());
    while (!closed)
    {
        if (!client.poll())
        {
            clientSignal.wait();
        }
    }
    CHECK(!a.unsubscribe(remaining));
    CHECK(cancelled == 2 && replies == 1 && closed == 1 && !a.task(req));
    // 已受理的握手在销毁时也只能结算一次。模块可在原线程重新启动。
    int failed = 0;
    CHECK(client.connect(
        port.load(),
        [](void *p, uint32_t id) {
            CHECK(!id);
            ++*static_cast<int *>(p);
        },
        &failed));
    client.destroy();
    CHECK(failed == 1 && client.initExternal());
    CHECK(!client.isFastChannel(connected));
    client.destroy();
    stop = true;
    Signal::wake(&hostSignal);
    hostThread.join();
    rl_client_sdk_loader::close(&c);
    runtime_sdk_loader::close(&h);
    CHECK(!h.module && !c.module);
}
