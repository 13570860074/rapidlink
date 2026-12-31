#include "client-sdk.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"
#include "dispatch/abi.h"
#include "dispatch/listeners.h"
#include "event-manager/event-manager.h"
#include "host-registry/host-registry-reader.h"
#include "host-registry/snapshot.h"
#include "protocol/host-app-info.h"
#include "protocol/wire-limits.h"
#include "system-manager/system-manager.h"
#include "task/request.h"
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace rapidlink;

namespace
{
    // 发起握手时还没有连接 ID。用 token 找回回调，握手成功后再关联本地 ID。
    struct PendingBind
    {
        rl_client_connect_fn callback;
        void *user;
    };

    // 只在订阅时按 flag 和字节内容匹配。事件派发、释放均直接使用宿主看到的 ID。
    struct Subscription
    {
        uint32_t flag;
        std::vector<uint8_t> filter;
        size_t references = 1;
    };

    struct Connection
    {
        HostRecord info;
        uintptr_t token;
        bool closing = false;
        std::unordered_map<uint64_t, Subscription> subscriptions = {};
    };

    /** 仅所属线程读写。快通道可能先于绑定结果到达，因此独立保存升级状态。 */
    struct ClientState
    {
        std::unordered_map<uintptr_t, PendingBind> pending;
        std::unordered_map<uint32_t, Connection> hosts;
        std::unordered_set<uint32_t> fast;
        std::vector<uintptr_t> failed;
        ListenerRegistry registry{rl_client_reply_error};
        uintptr_t nextToken = 0;
        Application *app = nullptr;
        bool stopping = false;
        unsigned depth = 0;
    };

    ClientState state;

    // claimed 只用于争用初始化权和检查卸载条件。业务入口先检查线程局部标记，
    // 避免从其他线程访问 state，也避免在每次收发时加锁。
    std::atomic_bool claimed{false};
    thread_local bool owner = false;

    Application *activeApp()
    {
        return owner && !state.stopping ? state.app : nullptr;
    }

    FTaskManager *activeTasks()
    {
        auto *app = activeApp();
        return app ? app->taskManager() : nullptr;
    }

    void finishBind(uintptr_t token, uint32_t id)
    {
        auto it = state.pending.find(token);
        if (it == state.pending.end())
        {
            return;
        }
        const auto item = it->second;
        // 先移除再调用。回调可以发起新握手或销毁会话，不能重复结算同一个 token。
        state.pending.erase(it);
        try
        {
            item.callback(item.user, id);
        }
        catch (...)
        {
            // 隔离用户异常，继续派发其余连接的结果。
        }
    }

    void finishFailures(void *)
    {
        std::vector<uintptr_t> failed;
        // 回调期间新产生的失败留在 state.failed，交给下一轮 poll。
        failed.swap(state.failed);
        for (auto token : failed)
        {
            finishBind(token, 0);
        }
    }

    // 连接层此时可能仍持有接收槽或会话迭代器，不能直接进入可重入的用户代码。
    // 成功由 runtime_dispatch_open 在登记协议版本后交付。失败没有 open 事件，另行投递。
    void onBind(void *, uintptr_t token, uint32_t id, const HostAppInfo *host)
    {
        if (state.stopping)
        {
            return;
        }
        if (id && host)
        {
            state.hosts.emplace(id, Connection{*host, token});
        }
        else
        {
            state.failed.push_back(token);
            state.app->systemManager()->threadDispatchService()->post(finishFailures, nullptr);
        }
    }

    void onFast(void *, uint32_t id, bool fast)
    {
        if (fast)
        {
            state.fast.insert(id);
        }
        else
        {
            state.fast.erase(id);
        }
    }

    void finalize()
    {
        Application::destroy();
        state.app = nullptr;
        state.hosts.clear();
        state.fast.clear();
        state.failed.clear();
        owner = false;
        state.stopping = false;
        // 旧会话的连接和工作线程已清理完毕，此时才允许其他线程重新初始化。
        claimed.store(false, std::memory_order_release);
    }

    // 发送过程中连接可能已关闭。只在仍然存活的连接表上撤销登记。
    void eraseSubscription(uint32_t id, uint64_t eventId)
    {
        const auto host = state.hosts.find(id);
        if (host != state.hosts.end())
        {
            host->second.subscriptions.erase(eventId);
        }
    }

    bool connected(uint32_t id)
    {
        if (!activeApp())
        {
            return false;
        }
        const auto it = state.hosts.find(id);
        return it != state.hosts.end() && !it->second.closing;
    }
} // namespace

FRuntimeActiveScope::FRuntimeActiveScope()
{
    ++state.depth;
}
FRuntimeActiveScope::~FRuntimeActiveScope()
{
    --state.depth;
    if (state.depth == 0 && state.stopping)
    {
        finalize();
    }
}

bool runtime_is_destroy_pending()
{
    return state.stopping;
}

uint32_t rl_client_abi_version()
{
    return RL_CLIENT_ABI_VERSION;
}
uint32_t rl_client_envelope_version()
{
    return envelope_proto_version();
}
void rl_client_free(const void *ptr)
{
    std::free(const_cast<void *>(ptr));
}

runtime_sdk_bool_t rl_client_init_external(runtime_wakeup_callback_t wake, void *user)
{
    if (claimed.exchange(true, std::memory_order_acq_rel))
    {
        return false;
    }
    try
    {
        state.app = Application::instance();
        state.app->onInit(std::make_unique<SystemManager>(wake, user));
        auto *events = state.app->eventManager();
        events->on(kHostBridge_Bind, reinterpret_cast<void *>(&onBind), nullptr);
        events->on(kHostBridge_FastChannelState, reinterpret_cast<void *>(&onFast), nullptr);
        owner = true;
        return true;
    }
    catch (...)
    {
        finalize();
        return false;
    }
}

void rl_client_destroy()
{
    sdkCall([&]() -> void {
        if (!activeApp())
        {
            return;
        }
        FRuntimeActiveScope guard;
        state.stopping = true;
        state.app->taskManager()->prepareDestroy();
        while (!state.pending.empty())
        {
            finishBind(state.pending.begin()->first, 0);
        }
        state.registry.detach();
    });
}

runtime_sdk_bool_t rl_client_try_destroy()
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        if (!owner)
        {
            return !claimed.load(std::memory_order_acquire);
        }
        if (!activeApp() || state.depth)
        {
            return false;
        }
        rl_client_destroy();
        return !owner;
    });
}

runtime_sdk_bool_t rl_client_poll()
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        auto *app = activeApp();
        if (!app || state.depth)
        {
            return false;
        }
        FRuntimeActiveScope guard;
        // 第一阶段可能投递入站帧，也可能在回调中请求销毁。会话仍有效时必须继续排空任务队列。
        const bool dispatched = app->systemManager()->threadDispatchService()->poll();
        const bool flushed = !state.stopping && app->taskManager()->flush();
        return dispatched || flushed;
    });
}

uint32_t rl_client_on(const runtime_callbacks_t *callbacks)
{
    return sdkCall([&] { return activeApp() ? state.registry.add(callbacks) : 0; });
}

runtime_sdk_bool_t rl_client_off(uint32_t id)
{
    return sdkCall([&] { return activeApp() && state.registry.remove(id); });
}

runtime_sdk_bool_t rl_client_list_hosts(runtime_host_info_t **items, uint32_t *count)
{
    return listHostSnapshot(items, count, listLiveHosts);
}

runtime_sdk_bool_t rl_client_connect(uint32_t port, const uint8_t *metadata, uint32_t size,
                                     rl_client_connect_fn callback, void *user)
{
    if (!activeApp() || !port || port > 65535 || !callback || size > kMaxMetadataSize || (size && !metadata))
    {
        return false;
    }
    FRuntimeActiveScope guard;
    const auto token = ++state.nextToken;
    try
    {
        std::vector<uint8_t> bytes;
        if (size)
        {
            bytes.assign(metadata, metadata + size);
        }
        if (!state.pending.emplace(token, PendingBind{callback, user}).second)
        {
            return false;
        }
        state.app->connectManager()->bind(port, token, false, bytes);
        return true;
    }
    catch (...)
    {
        state.pending.erase(token);
        return false;
    }
}

runtime_sdk_bool_t rl_client_host_info(uint32_t id, runtime_host_info_t **out)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        if (!out)
        {
            return false;
        }
        *out = nullptr;
        if (!activeApp())
        {
            return false;
        }
        auto it = state.hosts.find(id);
        uint32_t count;
        return it != state.hosts.end() && copyHostList({it->second.info}, out, &count);
    });
}

runtime_sdk_bool_t rl_client_close(uint32_t id)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        if (!connected(id))
        {
            return false;
        }
        FRuntimeActiveScope guard;
        state.hosts.at(id).closing = true;
        state.app->connectManager()->close(id);
        return true;
    });
}

runtime_sdk_bool_t rl_client_is_fast_channel(uint32_t id)
{
    return connected(id) && state.fast.count(id);
}
runtime_sdk_bool_t rl_client_is_in_sync_wait()
{
    return activeApp() && state.app->taskManager()->isInSyncWait();
}

void runtime_dispatch_open(uint32_t id)
{
    const auto it = state.hosts.find(id);
    if (it == state.hosts.end())
    {
        return;
    }
    // 先交付专属回调，允许它在首次 onOpen 之前安装业务监听。
    finishBind(it->second.token, id);
    state.registry.dispatchConnection(id, &runtime_callbacks_t::onOpen);
}

void runtime_dispatch_close(uint32_t id)
{
    // onClose 内仍可查询宿主快照，回调返回后才移除。
    state.registry.dispatchConnection(id, &runtime_callbacks_t::onClose);
    state.hosts.erase(id);
}

void runtime_dispatch_task(uint32_t id, const envelope_t *frame)
{
    state.registry.dispatchEnvelope(id, frame, &runtime_callbacks_t::onTask);
}

void runtime_dispatch_stream(uint32_t id, const envelope_t *frame)
{
    state.registry.dispatchEnvelope(id, frame, &runtime_callbacks_t::onStream);
}

void runtime_dispatch_event(uint32_t id, const envelope_t *frame)
{
    if (frame && (frame->ctrl & ENVELOPE_CTRL_END))
    {
        eraseSubscription(id, frame->id);
    }
    state.registry.dispatchEnvelope(id, frame, &runtime_callbacks_t::onEvent);
}

void runtime_dispatch_cancel(uint32_t id, const envelope_t *frame)
{
    state.registry.dispatchEnvelope(id, frame, &runtime_callbacks_t::onCancel);
}

void runtime_dispatch_reply(uint32_t id, const envelope_t *frame)
{
    state.registry.dispatchEnvelope(id, frame, &runtime_callbacks_t::onReply);
}

uint64_t rl_client_task(const runtime_task_options_t *options)
{
    return sdkCall([&] { return task_api::task(activeTasks(), options); });
}

uint64_t rl_client_async_task(const runtime_task_options_t *options, runtime_task_callback_t callback, void *user)
{
    return sdkCall([&] { return task_api::asyncTask(activeTasks(), options, callback, user); });
}

runtime_sdk_bool_t rl_client_sync_task(const runtime_task_options_t *options, runtime_reply_buffer_t *out)
{
    return sdkCall([&] { return task_api::syncTask(activeTasks(), options, out); });
}

uint64_t rl_client_stream(const runtime_stream_options_t *options)
{
    return sdkCall([&] { return task_api::stream(activeTasks(), options); });
}

runtime_sdk_bool_t rl_client_async_stream(const runtime_stream_options_t *options, runtime_stream_callback_t cb,
                                          void *user)
{
    return sdkCall([&] { return task_api::asyncStream(activeTasks(), options, cb, user); });
}

runtime_sdk_bool_t rl_client_sync_stream(const runtime_stream_options_t *options, runtime_envelope_t **out)
{
    return sdkCall([&] { return task_api::syncStream(activeTasks(), options, out); });
}

uint64_t rl_client_subscribe(const runtime_task_options_t *options)
{
    return sdkCall([&]() -> uint64_t {
        if (!options || !connected(options->clientId) || (options->payloadLen && !options->payload) ||
            options->payloadLen > kMaxWireFrameBytes - ENVELOPE_HEADER_SIZE_VERSION1)
        {
            return 0;
        }
        auto &subscriptions = state.hosts.at(options->clientId).subscriptions;
        for (auto &entry : subscriptions)
        {
            auto &sub = entry.second;
            if (sub.flag == options->flag && sub.filter.size() == options->payloadLen &&
                (sub.filter.empty() || !std::memcmp(sub.filter.data(), options->payload, sub.filter.size())))
            {
                ++sub.references;
                return entry.first;
            }
        }

        auto *tasks = activeTasks();
        auto frame = buildTaskEnvelope(*tasks, *options, false);
        frame.type = ENVELOPE_MESSAGE_EVENT;
        frame.ctrl = ENVELOPE_CTRL_OPEN;
        frame.seq = tasks->nextId();
        Subscription sub{options->flag, {}};
        if (options->payloadLen)
        {
            sub.filter.assign(options->payload, options->payload + options->payloadLen);
        }
        // 先保存独立快照，避免 Open 成功后再分配内存导致无法退订。
        if (!subscriptions.emplace(frame.id, std::move(sub)).second)
        {
            return 0;
        }
        try
        {
            if (tasks->send(options->clientId, frame))
            {
                return frame.id;
            }
        }
        catch (...)
        {
            // 和提交失败一样回滚，不能让下次登记复用未发送的 Open。
        }
        eraseSubscription(options->clientId, frame.id);
        return 0;
    });
}

/** 同一订阅反复触发时共用 eventId，每次分配新的 seq 以匹配本次回复。 */
static envelope_t eventFrame(const runtime_event_options_t &options, uint16_t ctrl)
{
    envelope_t frame = {};
    frame.type = ENVELOPE_MESSAGE_EVENT;
    frame.id = options.eventId;
    frame.seq = state.app->taskManager()->nextId();
    frame.ctrl = ctrl;
    frame.payload = options.payload;
    frame.payloadLen = options.payloadLen;
    return frame;
}

runtime_sdk_bool_t rl_client_unsubscribe(const runtime_event_options_t *options)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        if (!options || !connected(options->clientId) || (options->payloadLen && !options->payload) ||
            options->payloadLen > kMaxWireFrameBytes - ENVELOPE_HEADER_SIZE_VERSION1)
        {
            return false;
        }
        auto &subscriptions = state.hosts.at(options->clientId).subscriptions;
        auto it = subscriptions.find(options->eventId);
        if (it == subscriptions.end())
        {
            return false;
        }
        if (it->second.references > 1)
        {
            --it->second.references;
            return true;
        }
        if (!state.app->taskManager()->send(options->clientId, eventFrame(*options, ENVELOPE_CTRL_END)))
        {
            return false;
        }
        eraseSubscription(options->clientId, options->eventId);
        return true;
    });
}

runtime_sdk_bool_t rl_client_event(const runtime_event_options_t *options)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        return activeApp() && options && options->eventId &&
               state.app->taskManager()->send(options->clientId, eventFrame(*options, ENVELOPE_CTRL_NONE));
    });
}

runtime_sdk_bool_t rl_client_async_event(const runtime_event_options_t *options, runtime_event_callback_t cb,
                                         void *user)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        return activeApp() && options && options->eventId &&
               state.app->taskManager()->sendAsync(options->clientId, eventFrame(*options, ENVELOPE_CTRL_EXPECT_REPLY),
                                                   cb, user);
    });
}

runtime_sdk_bool_t rl_client_sync_event(const runtime_event_options_t *options, runtime_envelope_t **out)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        if (out)
        {
            *out = nullptr;
        }
        if (!activeApp() || !options || !options->eventId)
        {
            return false;
        }
        FRuntimeActiveScope guard;
        return state.app->taskManager()->sendSync(options->clientId, eventFrame(*options, ENVELOPE_CTRL_EXPECT_REPLY),
                                                  out);
    });
}

runtime_sdk_bool_t rl_client_reply(const runtime_reply_options_t *options)
{
    return sdkCall([&] { return task_api::reply(activeTasks(), options, ENVELOPE_CTRL_NONE); });
}

runtime_sdk_bool_t rl_client_reply_error(const runtime_reply_options_t *options)
{
    return sdkCall([&] { return task_api::reply(activeTasks(), options, ENVELOPE_CTRL_ERROR); });
}

runtime_sdk_bool_t rl_client_cancel(const runtime_cancel_options_t *options)
{
    return sdkCall([&] { return task_api::cancel(activeTasks(), options); });
}
