#include "client/src/connect-manager/host-connect/connection-event-queue.h"
#include "client/src/connect-manager/shared-memory/shared-memory-transport.h"
#include "host/src/connect-manager/shared-memory/shared-memory-transport.h"
#ifdef __APPLE__
#include "host/src/system-manager/thread-dispatch/mac-thread-dispatch.h"
#include <CoreFoundation/CoreFoundation.h>
#elif defined(_WIN32)
#include "host/src/system-manager/thread-dispatch/windows-thread-dispatch.h"
#include <windows.h>
#endif
#include <chrono>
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
        std::thread worker([&]() {
            next.wakeup();
            next.wakeup();
        });
        worker.join();
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
        check(stale == 0 && current == 1, "cancel and coalesce pending wakeups");
    }
#endif

#ifdef _WIN32
    void pumpThreadMessages()
    {
        MSG msg = {};
        while (::PeekMessageW(&msg, NULL, 0U, 0U, PM_REMOVE))
        {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
    }

    void checkPendingWakeup()
    {
        int stale = 0;
        {
            rapidlink::FWinThreadDispatch dispatch;
            check(dispatch.start([&]() { ++stale; }), "start win dispatch");
            dispatch.wakeup();
            dispatch.stop();
        }
        pumpThreadMessages();

        // 顺序重建时固定窗口类名应可复用，并发唤醒需合并为一次投递。
        int current = 0;
        rapidlink::FWinThreadDispatch next;
        check(next.start([&]() { ++current; }), "restart win dispatch");
        std::thread worker([&]() {
            next.wakeup();
            next.wakeup();
        });
        worker.join();
        const auto coalesceDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        while (current == 0 && std::chrono::steady_clock::now() < coalesceDeadline)
        {
            pumpThreadMessages();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        pumpThreadMessages();
        check(stale == 0 && current == 1, "win cancel and coalesce pending wakeups");

#ifdef NDEBUG
        // Release 防御：跨线程 stop 不应破坏创建线程上的窗口所有权与唤醒投递。
        std::thread wrongStop([&]() { next.stop(); });
        wrongStop.join();
        next.wakeup();
        const auto defenseDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        while (current < 2 && std::chrono::steady_clock::now() < defenseDeadline)
        {
            pumpThreadMessages();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(current == 2, "win cross-thread stop defense");
#endif

        // 模拟 UI 线程消息队列达到 USERPostMessageLimit，验证 ERROR_NOT_ENOUGH_QUOTA 后可自动补唤醒。
        const int beforeQuota = current;
        HWND dummy = ::CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
        check(dummy != NULL, "create quota dummy window");
        bool hitQuota = false;
        for (int i = 0; i < 20000; ++i)
        {
            ::SetLastError(ERROR_SUCCESS);
            if (!::PostMessageW(dummy, WM_USER + 0x200, 0, 0))
            {
                hitQuota = (::GetLastError() == ERROR_NOT_ENOUGH_QUOTA);
                break;
            }
        }
        check(hitQuota, "saturate thread posted message queue");

        std::thread quotaWorker([&]() {
            next.wakeup();
            next.wakeup();
        });
        quotaWorker.join();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

        // 排空占位消息，确认补唤醒线程成功投递且多次唤醒仍合并为一次回调。
        MSG msg = {};
        while (::PeekMessageW(&msg, dummy, WM_USER + 0x200, WM_USER + 0x200, PM_REMOVE))
        {
        }
        const auto retryDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (current == beforeQuota && std::chrono::steady_clock::now() < retryDeadline)
        {
            pumpThreadMessages();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        pumpThreadMessages();
        ::DestroyWindow(dummy);
        next.stop();
        check(current == beforeQuota + 1, "win quota retry wakeup delivery");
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

#ifdef _WIN32
    void checkSharedMemoryCollision()
    {
        rapidlink::FSharedMemoryTransport firstHost{rapidlink::FSharedMemoryServer::createNative()};
        SharedMemoryTransport firstClient;
        std::vector<uint64_t> firstIds;
        check(firstHost.listen(1U) && firstClient.open(firstHost.mappingName()), "open first shm");
        firstHost.setRecvCallback(
            [](void *ctx, const uint8_t *data, uint32_t size) {
                envelope_t msg = {};
                check(envelope_decode(data, size, &msg), "decode first shm");
                static_cast<std::vector<uint64_t> *>(ctx)->push_back(msg.id);
            },
            &firstIds);

        // 在后缀 .1 的请求事件名上预置一个已置位的手动复位事件，验证服务端能整体轮换到 .2。
        const std::string collidedEventName = firstHost.mappingName() + ".1.r";
        HANDLE preExistingEvent = ::CreateEventA(NULL, TRUE, TRUE, collidedEventName.c_str());
        check(preExistingEvent != NULL, "create colliding manual-reset event");

        rapidlink::FSharedMemoryTransport secondHost{rapidlink::FSharedMemoryServer::createNative()};
        SharedMemoryTransport secondClient;
        std::vector<uint64_t> secondIds;
        check(secondHost.listen(1U), "second shm listen with collision rotation");
        check(secondHost.mappingName() == firstHost.mappingName() + ".2", "rotate past mapping and event collisions");
        check(secondClient.open(secondHost.mappingName()), "open second shm");
        secondHost.setRecvCallback(
            [](void *ctx, const uint8_t *data, uint32_t size) {
                envelope_t msg = {};
                check(envelope_decode(data, size, &msg), "decode second shm");
                static_cast<std::vector<uint64_t> *>(ctx)->push_back(msg.id);
            },
            &secondIds);

        const auto p1 = packet(11U);
        const auto p2 = packet(22U);
        check(firstClient.send(p1.data(), static_cast<uint32_t>(p1.size())), "send first shm");
        check(secondClient.send(p2.data(), static_cast<uint32_t>(p2.size())), "send second shm");
        check(firstHost.poll() && firstIds.size() == 1U && firstIds[0] == 11ULL, "first shm unaffected");
        check(secondHost.poll() && secondIds.size() == 1U && secondIds[0] == 22ULL, "second shm independent");

        secondClient.close();
        secondHost.close();
        firstClient.close();
        firstHost.close();
        ::CloseHandle(preExistingEvent);
    }
#endif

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
} // namespace

int main()
{
    try
    {
#if defined(_WIN32) || defined(__APPLE__)
        checkPendingWakeup();
#endif
#ifdef _WIN32
        checkSharedMemoryCollision();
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
