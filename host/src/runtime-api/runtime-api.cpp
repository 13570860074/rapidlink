#include "host-registry/snapshot.h"
#include "task/request.h"
#include "dispatch/abi.h"
#include "dispatch/listeners.h"
#include "runtime-sdk.h"
#include "protocol/wire-limits.h"
#include "envelope.h"
#include "dispatch/runtime-internal.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"
#include "host-manager/host-manager.h"
#ifndef __EMSCRIPTEN__
#include "host-registry/host-registry-reader.h"
#endif
#include "system-manager/system-manager.h"
#include "task/task-manager.h"
#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace rapidlink;

namespace
{
    ListenerRegistry registry(runtime_reply_error);
    /** 主线程正在使用运行时的作用域层数，最外层退出后才能释放应用对象。 */
    uint32_t g_activeCallDepth = 0U;
    /** 回调内请求销毁时先标记，等待栈上的派发逻辑退出。 */
    bool g_destroyPending = false;
    /** 拦截清理过程中的重复销毁请求，例如 onDispose 再次调用 runtime_destroy。 */
    bool g_destroying = false;

    /** 协调跨线程入口和主线程销毁。停止接受新调用后，等待已进入的调用退出。 */
    std::mutex g_crossThreadMutex;
    std::condition_variable g_crossThreadCv;
    uint32_t g_crossThreadActiveCalls = 0U;
    bool g_appReady = false;
    std::thread::id g_runtimeThread;

    // 卸载入口不能先解引用可能正在析构的应用对象。
    bool onRuntimeThread()
    {
        std::lock_guard<std::mutex> lock(g_crossThreadMutex);
        return g_runtimeThread == std::thread::id() || g_runtimeThread == std::this_thread::get_id();
    }

    /** 业务入口先确认所属线程，再访问任务 ID、客户端表和订阅等主线程状态。 */
    FApplication *activeApp()
    {
        if (!pApplication || g_destroying || g_destroyPending || !pApplication->taskManager()->isMainThread())
        {
            return nullptr;
        }
        return pApplication;
    }

    FTaskManager *activeTasks()
    {
        auto *app = activeApp();
        return app ? app->taskManager() : nullptr;
    }

    /** 新的跨线程调用已被禁止，现有调用已退出。 */
    void finalizeDestroy()
    {
        g_destroying = true;
        g_destroyPending = false;
        delete pApplication;
        pApplication = NULL;
        g_destroying = false;
        std::lock_guard<std::mutex> lock(g_crossThreadMutex);
        g_runtimeThread = std::thread::id();
    }

} // namespace

FRuntimeActiveScope::FRuntimeActiveScope()
{
    ++g_activeCallDepth;
}

/** 最外层活动作用域负责完成延期销毁，内层退出时调用者仍可能访问应用状态。 */
FRuntimeActiveScope::~FRuntimeActiveScope()
{
    if (--g_activeCallDepth == 0U && g_destroyPending && !g_destroying && pApplication != NULL)
    {
        finalizeDestroy();
    }
}

bool runtime_is_destroy_pending(void)
{
    return g_destroying || g_destroyPending;
}

uint32_t runtime_abi_version(void)
{
    return RUNTIME_SDK_ABI_VERSION;
}

uint32_t runtime_envelope_version(void)
{
    return envelope_proto_version();
}

namespace
{
    /** 单条查询和列表共用同一布局，元数据紧跟在快照数组之后。 */
    void writeClientInfo(runtime_client_info_t &info, const FClientRecord &record, uint8_t *&cursor)
    {
        info.clientId = record.clientId;
        info.processId = record.processId;
        info.envelopeProtoVersion = record.envelopeProtoVersion;
        info.metadataSize = static_cast<uint32_t>(record.metadata.size());
        info.metadata = record.metadata.empty() ? NULL : cursor;
        if (!record.metadata.empty())
        {
            std::memcpy(cursor, record.metadata.data(), record.metadata.size());
            cursor += record.metadata.size();
        }
    }

    inline runtime_sdk_bool_t toSdkBool(bool ok)
    {
        return static_cast<runtime_sdk_bool_t>(ok ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE);
    }

    runtime_sdk_bool_t initRuntimeInternal(const runtime_init_options_t *options, EDispatchMode mode,
                                           runtime_wakeup_callback_t onWakeup, void *userData)
    {
        if (options != NULL && (options->metadataSize > rapidlink::kMaxMetadataSize ||
                                (options->metadataSize > 0U && options->metadata == NULL)))
        {
            return RUNTIME_SDK_FALSE;
        }

        if (g_destroying || g_destroyPending)
        {
            return RUNTIME_SDK_FALSE;
        }

        if (pApplication != NULL)
        {
            const bool compatible = pApplication->taskManager()->isMainThread() &&
                                    pApplication->systemManager()->threadDispatchService()->mode() == mode;
            return toSdkBool(compatible);
        }

        FThreadDispatchConfig dispatchConfig;
        dispatchConfig.mode = mode;
        if (mode == EDispatchMode::External)
        {
            dispatchConfig.onWakeup = onWakeup;
            dispatchConfig.wakeupUserData = userData;
        }

        {
            std::lock_guard<std::mutex> lock(g_crossThreadMutex);
            g_runtimeThread = std::this_thread::get_id();
        }
        try
        {
            pApplication = new FApplication(dispatchConfig);
            if (options != NULL)
            {
                if (options->hostType != NULL && options->hostType[0] != '\0')
                {
                    pApplication->hostManager()->setHostType(options->hostType);
                }
                if (options->metadata != NULL && options->metadataSize > 0U)
                {
                    pApplication->hostManager()->setMetadata(options->metadata, options->metadataSize);
                }
            }
            if (pApplication->onInit())
            {
                std::lock_guard<std::mutex> lock(g_crossThreadMutex);
                g_appReady = true;
                return RUNTIME_SDK_TRUE;
            }
        }
        catch (...)
        {
            /** 构造、派发器初始化和监听失败统一回滚，异常不穿过 C ABI。 */
        }
        finalizeDestroy();
        return RUNTIME_SDK_FALSE;
    }
} // namespace

runtime_sdk_bool_t runtime_init(const runtime_init_options_t *options)
{
    return sdkCall([&] { return initRuntimeInternal(options, EDispatchMode::Platform, NULL, NULL); });
}

runtime_sdk_bool_t runtime_init_external(const runtime_init_options_t *options, runtime_wakeup_callback_t onWakeup,
                                         void *userData)
{
    return sdkCall([&] { return initRuntimeInternal(options, EDispatchMode::External, onWakeup, userData); });
}

runtime_sdk_bool_t runtime_host_info(runtime_host_info_t **outInfo)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        if (outInfo != NULL)
        {
            *outInfo = NULL;
        }
        FApplication *app = activeApp();
        if (outInfo == NULL || app == NULL)
        {
            return RUNTIME_SDK_FALSE;
        }

        const auto host = app->hostManager()->hostInfo();
        const auto &hostType = host.hostType;
        const auto &metadata = host.metadata;

        const size_t totalBytes = sizeof(runtime_host_info_t) + hostType.size() + 1U + metadata.size();
        uint8_t *block = static_cast<uint8_t *>(std::malloc(totalBytes));
        if (block == NULL)
        {
            return RUNTIME_SDK_FALSE;
        }
        std::memset(block, 0, totalBytes);

        runtime_host_info_t *info = reinterpret_cast<runtime_host_info_t *>(block);
        uint8_t *cursor = block + sizeof(runtime_host_info_t);

        info->hostPort = host.hostPort;
        info->processId = host.processId;
        info->envelopeProtoVersion = host.envelopeProtoVersion;
        info->metadataSize = static_cast<uint32_t>(metadata.size());

        char *typeDst = reinterpret_cast<char *>(cursor);
        if (!hostType.empty())
        {
            std::memcpy(typeDst, hostType.data(), hostType.size());
        }
        typeDst[hostType.size()] = '\0';
        info->hostType = typeDst;
        cursor += hostType.size() + 1U;

        if (!metadata.empty())
        {
            std::memcpy(cursor, metadata.data(), metadata.size());
            info->metadata = cursor;
        }
        else
        {
            info->metadata = NULL;
        }

        *outInfo = info;
        return RUNTIME_SDK_TRUE;
    });
}

runtime_sdk_bool_t runtime_list_hosts(runtime_host_info_t **outHosts, uint32_t *outCount)
{
    return listHostSnapshot(outHosts, outCount, [] {
#ifdef __EMSCRIPTEN__
        return std::vector<HostRecord>();
#else
        FApplication *app = activeApp();
        return app ? app->hostManager()->listHosts() : rapidlink::listLiveHosts();
#endif
    });
}

runtime_sdk_bool_t runtime_client_info(uint32_t clientId, runtime_client_info_t **outInfo)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        if (outInfo != NULL)
        {
            *outInfo = NULL;
        }
        FApplication *app = activeApp();
        if (outInfo == NULL || clientId == 0U || app == NULL)
        {
            return RUNTIME_SDK_FALSE;
        }

        FClientRecord rec;
        if (!app->taskManager()->clientInfo(clientId, rec))
        {
            return RUNTIME_SDK_FALSE;
        }

        const size_t totalBytes = sizeof(runtime_client_info_t) + rec.metadata.size();
        uint8_t *block = static_cast<uint8_t *>(std::malloc(totalBytes));
        if (block == NULL)
        {
            return RUNTIME_SDK_FALSE;
        }
        std::memset(block, 0, totalBytes);

        runtime_client_info_t *info = reinterpret_cast<runtime_client_info_t *>(block);
        uint8_t *cursor = block + sizeof(runtime_client_info_t);

        writeClientInfo(*info, rec, cursor);

        *outInfo = info;
        return RUNTIME_SDK_TRUE;
    });
}

runtime_sdk_bool_t runtime_list_clients(runtime_client_info_t **outClients, uint32_t *outCount)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        if (outClients != NULL)
        {
            *outClients = NULL;
        }
        if (outCount != NULL)
        {
            *outCount = 0U;
        }
        FApplication *app = activeApp();
        if (outClients == NULL || outCount == NULL || app == NULL)
        {
            return RUNTIME_SDK_FALSE;
        }

        const std::vector<FClientRecord> records = app->taskManager()->listClients();
        if (records.empty())
        {
            return RUNTIME_SDK_TRUE;
        }

        size_t totalBytes = records.size() * sizeof(runtime_client_info_t);
        for (size_t i = 0U; i < records.size(); ++i)
        {
            totalBytes += records[i].metadata.size();
        }

        uint8_t *block = static_cast<uint8_t *>(std::malloc(totalBytes));
        if (block == NULL)
        {
            return RUNTIME_SDK_FALSE;
        }
        std::memset(block, 0, totalBytes);

        runtime_client_info_t *items = reinterpret_cast<runtime_client_info_t *>(block);
        uint8_t *cursor = block + records.size() * sizeof(runtime_client_info_t);

        for (size_t i = 0U; i < records.size(); ++i)
        {
            writeClientInfo(items[i], records[i], cursor);
        }

        *outClients = items;
        *outCount = static_cast<uint32_t>(records.size());
        return RUNTIME_SDK_TRUE;
    });
}

void runtime_destroy(void)
{
    sdkCall([&]() -> void {
        if (!onRuntimeThread() || g_destroying || g_destroyPending)
        {
            return;
        }
        /** 先停止新派发，保留监听器直至本次清理结束。正在执行的回调另有快照。 */
        auto oldListeners = registry.detach();
        if (!pApplication)
        {
            return;
        }
        {
            // 关闭跨线程入口后再等待，防止等待期间新调用持续取得应用对象。
            std::unique_lock<std::mutex> lock(g_crossThreadMutex);
            g_appReady = false;
            g_crossThreadCv.wait(lock, []() { return g_crossThreadActiveCalls == 0U; });
        }
        if (g_activeCallDepth > 0U)
        {
            g_destroyPending = true;
            pApplication->systemManager()->threadDispatchService()->stopAccepting();
            pApplication->taskManager()->prepareDestroy();
            return;
        }
        finalizeDestroy();
    });
}

/** 供动态加载器使用。只有本次能同步完成销毁时才允许卸载，拒绝时保持原状态。 */
extern "C" RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_try_destroy(void)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        if (!onRuntimeThread() || g_activeCallDepth != 0U || g_destroying || g_destroyPending)
        {
            return RUNTIME_SDK_FALSE;
        }
        runtime_destroy();
        return toSdkBool(!pApplication && registry.empty());
    });
}

runtime_sdk_bool_t runtime_poll(void)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        FApplication *app = activeApp();
        if (app == NULL)
        {
            return RUNTIME_SDK_FALSE;
        }
        FThreadDispatchService *dispatch = app->systemManager()->threadDispatchService();
        if (dispatch->mode() != EDispatchMode::External)
        {
            return RUNTIME_SDK_FALSE;
        }

        FRuntimeActiveScope activeScope;
        bool hadActivity = false;
        if (app->connectManager()->poll())
        {
            hadActivity = true;
        }
        if (g_destroyPending)
        {
            return toSdkBool(hadActivity);
        }
        if (dispatch->pollExternal())
        {
            hadActivity = true;
        }
        if (g_destroyPending)
        {
            return toSdkBool(hadActivity);
        }
        if (app->taskManager()->flush())
        {
            hadActivity = true;
        }
        return toSdkBool(hadActivity);
    });
}

void runtime_dispatch_open(uint32_t clientId)
{
    registry.dispatchConnection(clientId, &runtime_callbacks_t::onOpen);
}

void runtime_dispatch_close(uint32_t clientId)
{
    registry.dispatchConnection(clientId, &runtime_callbacks_t::onClose);
}

void runtime_dispatch_task(uint32_t clientId, const envelope_t *envelope)
{
    registry.dispatchEnvelope(clientId, envelope, &runtime_callbacks_t::onTask);
}

void runtime_dispatch_stream(uint32_t clientId, const envelope_t *envelope)
{
    registry.dispatchEnvelope(clientId, envelope, &runtime_callbacks_t::onStream);
}

void runtime_dispatch_event(uint32_t clientId, const envelope_t *envelope)
{
    registry.dispatchEnvelope(clientId, envelope, &runtime_callbacks_t::onEvent);
}

void runtime_dispatch_cancel(uint32_t clientId, const envelope_t *envelope)
{
    registry.dispatchEnvelope(clientId, envelope, &runtime_callbacks_t::onCancel);
}

void runtime_dispatch_reply(uint32_t clientId, const envelope_t *envelope)
{
    registry.dispatchEnvelope(clientId, envelope, &runtime_callbacks_t::onReply);
}

uint32_t runtime_on(const runtime_callbacks_t *callbacks)
{
    return sdkCall([&] { return pApplication && !activeApp() ? 0U : registry.add(callbacks); });
}

runtime_sdk_bool_t runtime_off(uint32_t id)
{
    return sdkCall([&] { return (!pApplication || activeApp()) && registry.remove(id); });
}

uint32_t runtime_event_count(uint32_t flag)
{
    return sdkCall([&]() -> uint32_t {
        FApplication *app = activeApp();
        if (app == NULL)
        {
            return 0U;
        }
        return app->taskManager()->eventService()->eventCount(flag);
    });
}

uint64_t runtime_task(const runtime_task_options_t *options)
{
    return sdkCall([&] { return task_api::task(activeTasks(), options); });
}

uint64_t runtime_async_task(const runtime_task_options_t *options, runtime_task_callback_t callback, void *userData)
{
    return sdkCall([&] { return task_api::asyncTask(activeTasks(), options, callback, userData); });
}

runtime_sdk_bool_t runtime_close_client(uint32_t clientId)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        if (clientId == 0U)
        {
            return RUNTIME_SDK_FALSE;
        }
        std::unique_lock<std::mutex> lock(g_crossThreadMutex);
        if (!g_appReady)
        {
            return RUNTIME_SDK_FALSE;
        }
        FApplication *app = pApplication;
        if (app->taskManager()->isMainThread())
        {
            /** WASM 断连可以内联派发 onClose，回调前释放锁并推迟可能的销毁。 */
            lock.unlock();
            FRuntimeActiveScope activeScope;
            return toSdkBool(app->connectManager()->disconnectClient(clientId));
        }
#ifdef __EMSCRIPTEN__
        return RUNTIME_SDK_FALSE;
#else
        ++g_crossThreadActiveCalls;
        lock.unlock();
        struct FCrossThreadCallGuard
        {
            ~FCrossThreadCallGuard()
            {
                std::lock_guard<std::mutex> guard(g_crossThreadMutex);
                if (--g_crossThreadActiveCalls == 0U)
                {
                    g_crossThreadCv.notify_all();
                }
            }
        } guard;
        return toSdkBool(app->connectManager()->disconnectClient(clientId));
#endif
    });
}

runtime_sdk_bool_t runtime_is_fast_channel(uint32_t id)
{
    auto *app = activeApp();
    return toSdkBool(app && app->connectManager()->isFastChannel(id));
}

runtime_sdk_bool_t runtime_is_in_sync_wait(void)
{
    FApplication *app = activeApp();
    if (app == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    return toSdkBool(app->taskManager()->isInSyncWait());
}

runtime_sdk_bool_t runtime_sync_task(const runtime_task_options_t *options, runtime_reply_buffer_t *out)
{
    return sdkCall([&] { return task_api::syncTask(activeTasks(), options, out); });
}

uint64_t runtime_stream(const runtime_stream_options_t *options)
{
    return sdkCall([&] { return task_api::stream(activeTasks(), options); });
}

runtime_sdk_bool_t runtime_async_stream(const runtime_stream_options_t *options, runtime_stream_callback_t callback,
                                        void *userData)
{
    return sdkCall([&] { return task_api::asyncStream(activeTasks(), options, callback, userData); });
}

runtime_sdk_bool_t runtime_sync_stream(const runtime_stream_options_t *options, runtime_envelope_t **outReply)
{
    return sdkCall([&] { return task_api::syncStream(activeTasks(), options, outReply); });
}

void runtime_free(const void *ptr)
{
    std::free(const_cast<void *>(ptr));
}

runtime_sdk_bool_t runtime_reply(const runtime_reply_options_t *options)
{
    return sdkCall([&] { return task_api::reply(activeTasks(), options, ENVELOPE_CTRL_NONE); });
}

runtime_sdk_bool_t runtime_reply_error(const runtime_reply_options_t *options)
{
    return sdkCall([&] { return task_api::reply(activeTasks(), options, ENVELOPE_CTRL_ERROR); });
}

runtime_sdk_bool_t runtime_cancel(const runtime_cancel_options_t *options)
{
    return sdkCall([&] { return task_api::cancel(activeTasks(), options); });
}

runtime_sdk_bool_t runtime_event_envelopes(uint32_t flag, runtime_event_item_t **outItems, uint32_t *outCount)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        if (outItems != NULL)
        {
            *outItems = NULL;
        }
        if (outCount != NULL)
        {
            *outCount = 0U;
        }
        FApplication *app = activeApp();
        if (app == NULL || outItems == NULL || outCount == NULL)
        {
            return RUNTIME_SDK_FALSE;
        }
        return toSdkBool(app->taskManager()->eventService()->eventEnvelopes(flag, outItems, outCount));
    });
}

runtime_sdk_bool_t runtime_event(const runtime_event_options_t *options)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        FApplication *app = activeApp();
        if (app == NULL || options == NULL)
        {
            return RUNTIME_SDK_FALSE;
        }
        return toSdkBool(app->taskManager()->eventService()->emit(*options));
    });
}

runtime_sdk_bool_t runtime_async_event(const runtime_event_options_t *options, runtime_event_callback_t callback,
                                       void *userData)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        FApplication *app = activeApp();
        if (app == NULL || options == NULL)
        {
            return RUNTIME_SDK_FALSE;
        }
        return toSdkBool(app->taskManager()->eventService()->asyncEmit(*options, callback, userData));
    });
}

runtime_sdk_bool_t runtime_sync_event(const runtime_event_options_t *options, runtime_envelope_t **outReply)
{
    return sdkCall([&]() -> runtime_sdk_bool_t {
        if (outReply != NULL)
        {
            *outReply = NULL;
        }
        FApplication *app = activeApp();
        if (app == NULL || options == NULL)
        {
            return RUNTIME_SDK_FALSE;
        }
        FRuntimeActiveScope activeScope;
        return toSdkBool(app->taskManager()->eventService()->syncEmit(*options, outReply));
    });
}
