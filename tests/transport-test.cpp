#include "client/src/connect-manager/host-connect/connection-event-queue.h"
#include "client/src/connect-manager/shared-memory/shared-memory-transport.h"
#include "host/src/connect-manager/shared-memory/shared-memory-transport.h"
#ifdef __APPLE__
#include "host/src/system-manager/thread-dispatch/mac-thread-dispatch.h"
#include <CoreFoundation/CoreFoundation.h>
#endif
#include <cstdio>
#include <stdexcept>
#include <thread>
#include <vector>

namespace
{
    void check(bool ok, const char *details)
    {
        if (!ok)
        {
            throw std::runtime_error(details);
        }
    }

#ifdef __APPLE__
    void checkPendingWakeup()
    {
        int stale = 0;
        {
            rapidlink::FMacThreadDispatch dispatch;
            check(dispatch.start([&]() { ++stale; }), "start main loop");
            dispatch.wakeup();
            dispatch.stop();
        }
        // 新派发器驱动同一个主循环，已注销的事件源不应再被调用。
        int current = 0;
        rapidlink::FMacThreadDispatch next;
        check(next.start([&]() { ++current; }), "restart main loop");
        std::thread worker([&]() { next.wakeup(); next.wakeup(); });
        worker.join();
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
        check(stale == 0 && current == 1, "cancel and coalesce pending wakeups");
    }
#endif

    void checkWebSocketOrder()
    {
        ConnectionEventQueue<int> events;
        events.start();
        check(events.push(1), "enqueue first");
        std::vector<int> delivered;
        events.drainBatch([&](int first) {
            // 主线程刚取走第一批，I/O 线程在第一条消息转交之前收到第二条。
            std::thread receiver([&]() {
                if (events.canDispatchDirectly())
                {
                    delivered.push_back(2);
                }
                else
                {
                    events.push(2);
                }
            });
            receiver.join();
            delivered.push_back(first);
        });
        check(!events.canDispatchDirectly(), "queued successor must keep bypass closed");
        events.drainBatch([&](int next) { delivered.push_back(next); });
        check(delivered == std::vector<int>({1, 2}) && events.canDispatchDirectly(), "WebSocket FIFO");
        events.stop();
        check(!events.push(3) && !events.canDispatchDirectly(), "stopped queue");
    }

    std::vector<uint8_t> packet(uint64_t id)
    {
        envelope_t frame = {};
        frame.version = envelope_proto_version();
        frame.type = ENVELOPE_MESSAGE_REQUEST;
        frame.id = id;
        std::vector<uint8_t> data(ENVELOPE_HEADER_SIZE_VERSION1);
        check(envelope_encode_header(&frame, data.data(), ENVELOPE_HEADER_SIZE_VERSION1) == data.size(), "encode");
        return data;
    }

    struct Channel
    {
        rapidlink::FSharedMemoryTransport host{rapidlink::FSharedMemoryServer::createNative()};
        SharedMemoryTransport client;
        std::vector<uint64_t> ids;

        Channel()
        {
            check(host.listen(1U) && client.open(host.mappingName()), "create shared memory");
            host.setRecvCallback(receive, this);
        }

        static void receive(void *context, const uint8_t *data, uint32_t size)
        {
            auto &channel = *static_cast<Channel *>(context);
            envelope_t msg = {};
            check(envelope_decode(data, size, &msg), "decode");
            channel.ids.push_back(msg.id);
            if (msg.id == 1U)
            {
                const auto third = packet(3U);
                check(channel.client.send(third.data(), static_cast<uint32_t>(third.size())), "send third");
                check(channel.host.poll(), "nested poll");
                check(channel.ids == std::vector<uint64_t>({1, 2, 3}), "nested frames must remain visible");
            }
        }
    };

    void checkReentryAndFaults()
    {
        Channel channel;
        auto first = packet(1);
        const auto second = packet(2);
        first.insert(first.end(), second.begin(), second.end());
        check(channel.client.send(first.data(), static_cast<uint32_t>(first.size())), "combined frames");
        check(channel.host.poll() && channel.ids.size() == 3U, "dispatch each frame once");

        auto bad = packet(4);
        bad[0] = 2U;
        check(channel.client.send(bad.data(), 2U), "split prefix");
        channel.host.poll();
        check(channel.host.isOpen(), "partial version");
        check(channel.client.send(bad.data() + 2, 2U), "complete prefix");
        channel.host.poll();
        check(!channel.host.isOpen() && channel.ids.size() == 3U, "host must stop on unknown version");
    }

    void checkBackpressure()
    {
        Channel channel;
        // 故意停读，令宿主积压 4095 条完整帧。恢复后要保持发送顺序且队列应完全排空。
        constexpr uint32_t count = 4096;
        for (uint32_t i = 1; i <= count; ++i)
        {
            const auto data = packet(i);
            check(channel.host.send(data.data(), static_cast<uint32_t>(data.size())), "queue message");
        }
        check(channel.host.hasPendingOutbound(), "backlog");
        const auto peak = channel.host.queueDepth();
        check(peak.outbound == count - 1 && peak.deferredInbound == 0U, "single slot plus queued frames");
        std::vector<uint8_t> data;
        for (uint32_t i = 1; i <= count; ++i)
        {
            check(channel.client.pollOne(data) == SharedMemoryTransport::PollResult::MessageReady, "read message");
            check(data == packet(i), "backpressure FIFO");
            channel.host.poll();
        }
        check(!channel.host.hasPendingOutbound() && channel.host.queueDepth().outbound == 0U, "queue drained");
        auto bad = packet(1);
        bad[0] = 0U;
        check(channel.host.send(bad.data(), static_cast<uint32_t>(bad.size())), "send unknown version");
        check(channel.client.pollOne(data) == SharedMemoryTransport::PollResult::Empty && !channel.client.isOpen(),
              "client must stop on unknown version");
    }
}

int main()
{
    try
    {
#ifdef __APPLE__
        checkPendingWakeup();
#endif
        checkWebSocketOrder();
        checkReentryAndFaults();
        checkBackpressure();
        return 0;
    }
    catch (const std::exception &error)
    {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
