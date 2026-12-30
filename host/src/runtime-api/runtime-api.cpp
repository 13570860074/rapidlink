#include "runtime-sdk.h"
#include "protocol/wire-limits.h"
#include "envelope.h"
#include "runtime-internal.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"
#include "host-manager/host-manager.h"
#ifndef __EMSCRIPTEN__
#include "host-registry/host-registry-reader.h"
#endif
#include "system-manager/system-manager.h"
#include "task-manager/task-manager.h"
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
    /** 统一监听器条目（析构时自动触发 onDispose，保证重入派发期间 userData 始终有效） */
    struct FListenerEntry
    {
        uint32_t id = 0U;
        runtime_callbacks_t callbacks = {};

        ~FListenerEntry()
        {
            if (this->callbacks.onDispose != NULL)
            {
                try
                {
                    FRuntimeActiveScope activeScope;
                    this->callbacks.onDispose(this->callbacks.userData);
                }
                catch (...)
                {
                }
            }
        }
    };
    using ListenerList = std::vector<std::shared_ptr<FListenerEntry>>;
    /** 监听表以只读快照发布。当前回调即使移除自身，快照中的 userData 仍可用到本轮结束。 */
    std::shared_ptr<const ListenerList> g_listeners;
    uint32_t g_nextListenerId = 1U;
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

    /** 每轮派发持有自己的只读快照。回调中增删监听器只影响之后的派发。 */
    template <typename TFn>
    void dispatchListeners(TFn &&invoke)
    {
        const auto listeners = g_listeners;
        if (listeners == nullptr)
        {
            return;
        }
        for (const auto &entry : *listeners)
        {
            try
            {
                invoke(entry->callbacks);
            }
            catch (...)
            {
            }
        }
    }

    typedef void(RUNTIME_SDK_CALL *EnvelopeCallbackFn)(void *, uint32_t, const runtime_envelope_t *);
    using EnvelopeCallbackMember = EnvelopeCallbackFn runtime_callbacks_t::*;

    /** 只在 SDK 边界生成业务视图。所有监听器共用本轮借用的载荷，返回后不得保存指针。 */
    void dispatchEnvelopeListeners(uint32_t clientId, const envelope_t *envelope, EnvelopeCallbackMember member)
    {
        const auto message = runtime_message_view(*envelope);
        uint32_t handlerCount = 0U;
        bool hasError = false;
        std::string errorMessage;
        dispatchListeners([&](const runtime_callbacks_t &callbacks)
                          {
            const auto fn = callbacks.*member;
            if (!fn)
            {
                return;
            }
            ++handlerCount;
            try
            {
                fn(callbacks.userData, clientId, &message);
            }
            catch (const std::exception &e)
            {
                if (!hasError)
                {
                    hasError = true;
                    errorMessage = e.what() != nullptr ? e.what() : "Unhandled host exception";
                }
            }
            catch (...)
            {
                if (!hasError)
                {
                    hasError = true;
                    errorMessage = "Unhandled host exception";
                }
            } });

        /** 已回复或已取消的请求由 replyInbound 统一拒绝二次回包。 */
        if ((envelope->ctrl & ENVELOPE_CTRL_EXPECT_REPLY) && (handlerCount == 0U || hasError))
        {
            if (handlerCount == 0U)
            {
                errorMessage = "No handler registered";
            }
            runtime_reply_options_t errOpts = {};
            errOpts.clientId = clientId;
            errOpts.taskId = envelope->id;
            errOpts.seq = envelope->seq;
            errOpts.payloadLen = static_cast<uint32_t>(errorMessage.size());
            errOpts.payload = reinterpret_cast<const uint8_t *>(errorMessage.data());
            runtime_reply_error(&errOpts);
        }
    }
}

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

    runtime_sdk_bool_t initRuntimeInternal(
        const runtime_init_options_t *options,
        EDispatchMode mode,
        runtime_wakeup_callback_t onWakeup,
        void *userData)
    {
        if (options != NULL &&
            (options->metadataSize > rapidlink::kMaxMetadataSize ||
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
            return compatible ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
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
}

runtime_sdk_bool_t runtime_init(const runtime_init_options_t *options)
{
    return initRuntimeInternal(options, EDispatchMode::Platform, NULL, NULL);
}

runtime_sdk_bool_t runtime_init_external(
    const runtime_init_options_t *options,
    runtime_wakeup_callback_t onWakeup,
    void *userData)
{
    return initRuntimeInternal(options, EDispatchMode::External, onWakeup, userData);
}

runtime_sdk_bool_t runtime_host_info(runtime_host_info_t **outInfo)
{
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
}

runtime_sdk_bool_t runtime_list_hosts(runtime_host_info_t **outHosts, uint32_t *outCount)
{
    if (outHosts != NULL)
    {
        *outHosts = NULL;
    }
    if (outCount != NULL)
    {
        *outCount = 0U;
    }
    if (outHosts == NULL || outCount == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }

#ifdef __EMSCRIPTEN__
    return RUNTIME_SDK_TRUE;
#else
    FApplication *app = activeApp();
    const auto records = app ? app->hostManager()->listHosts() : rapidlink::listLiveHosts();
    if (records.empty())
    {
        return RUNTIME_SDK_TRUE;
    }

    size_t totalBytes = records.size() * sizeof(runtime_host_info_t);
    for (size_t i = 0U; i < records.size(); ++i)
    {
        totalBytes += records[i].hostType.size() + 1U;
        totalBytes += records[i].metadata.size();
    }

    uint8_t *block = static_cast<uint8_t *>(std::malloc(totalBytes));
    if (block == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    std::memset(block, 0, totalBytes);

    runtime_host_info_t *items = reinterpret_cast<runtime_host_info_t *>(block);
    uint8_t *cursor = block + records.size() * sizeof(runtime_host_info_t);

    for (size_t i = 0U; i < records.size(); ++i)
    {
        const rapidlink::HostRecord &rec = records[i];
        items[i].hostPort = rec.hostPort;
        items[i].processId = rec.processId;
        items[i].envelopeProtoVersion = rec.envelopeProtoVersion;
        items[i].metadataSize = static_cast<uint32_t>(rec.metadata.size());

        char *typeDst = reinterpret_cast<char *>(cursor);
        if (!rec.hostType.empty())
        {
            std::memcpy(typeDst, rec.hostType.data(), rec.hostType.size());
        }
        typeDst[rec.hostType.size()] = '\0';
        items[i].hostType = typeDst;
        cursor += rec.hostType.size() + 1U;

        if (!rec.metadata.empty())
        {
            std::memcpy(cursor, rec.metadata.data(), rec.metadata.size());
            items[i].metadata = cursor;
            cursor += rec.metadata.size();
        }
        else
        {
            items[i].metadata = NULL;
        }
    }

    *outHosts = items;
    *outCount = static_cast<uint32_t>(records.size());
    return RUNTIME_SDK_TRUE;
#endif
}

runtime_sdk_bool_t runtime_client_info(uint32_t clientId, runtime_client_info_t **outInfo)
{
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
}

runtime_sdk_bool_t runtime_list_clients(runtime_client_info_t **outClients, uint32_t *outCount)
{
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
}

void runtime_destroy(void)
{
    if (!onRuntimeThread() || g_destroying || g_destroyPending)
    {
        return;
    }
    /** 先停止新派发，保留监听器直至本次清理结束。正在执行的回调另有快照。 */
    auto oldListeners = std::move(g_listeners);
    if (!pApplication)
    {
        return;
    }
    {
        // 关闭跨线程入口后再等待，防止等待期间新调用持续取得应用对象。
        std::unique_lock<std::mutex> lock(g_crossThreadMutex);
        g_appReady = false;
        g_crossThreadCv.wait(lock, []()
                             { return g_crossThreadActiveCalls == 0U; });
    }
    if (g_activeCallDepth > 0U)
    {
        g_destroyPending = true;
        pApplication->systemManager()->threadDispatchService()->stopAccepting();
        pApplication->taskManager()->prepareDestroy();
        return;
    }
    finalizeDestroy();
}

/** 供动态加载器使用。只有本次能同步完成销毁时才允许卸载，拒绝时保持原状态。 */
extern "C" RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_try_destroy(void)
{
    if (!onRuntimeThread() || g_activeCallDepth != 0U || g_destroying || g_destroyPending)
    {
        return RUNTIME_SDK_FALSE;
    }
    runtime_destroy();
    return !pApplication && !g_listeners ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_poll(void)
{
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
        return hadActivity ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
    }
    if (dispatch->pollExternal())
    {
        hadActivity = true;
    }
    if (g_destroyPending)
    {
        return hadActivity ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
    }
    if (app->taskManager()->flush())
    {
        hadActivity = true;
    }
    return hadActivity ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

void runtime_dispatch_open(uint32_t clientId)
{
    dispatchListeners([clientId](const runtime_callbacks_t &cb)
                      {
        if (cb.onOpen != NULL)
        {
            cb.onOpen(cb.userData, clientId);
        } });
}

void runtime_dispatch_close(uint32_t clientId)
{
    dispatchListeners([clientId](const runtime_callbacks_t &cb)
                      {
        if (cb.onClose != NULL)
        {
            cb.onClose(cb.userData, clientId);
        } });
}

void runtime_dispatch_task(uint32_t clientId, const envelope_t *envelope)
{
    if (envelope == NULL)
    {
        return;
    }
    dispatchEnvelopeListeners(clientId, envelope, &runtime_callbacks_t::onTask);
}

void runtime_dispatch_stream(uint32_t clientId, const envelope_t *envelope)
{
    if (envelope == NULL)
    {
        return;
    }
    dispatchEnvelopeListeners(clientId, envelope, &runtime_callbacks_t::onStream);
}

void runtime_dispatch_event(uint32_t clientId, const envelope_t *envelope)
{
    if (envelope == NULL)
    {
        return;
    }
    dispatchEnvelopeListeners(clientId, envelope, &runtime_callbacks_t::onEvent);
}

void runtime_dispatch_cancel(uint32_t clientId, const envelope_t *envelope)
{
    if (envelope == NULL)
    {
        return;
    }
    dispatchEnvelopeListeners(clientId, envelope, &runtime_callbacks_t::onCancel);
}

void runtime_dispatch_reply(uint32_t clientId, const envelope_t *envelope)
{
    if (envelope == NULL)
    {
        return;
    }
    dispatchEnvelopeListeners(clientId, envelope, &runtime_callbacks_t::onReply);
}

uint32_t runtime_on(const runtime_callbacks_t *callbacks)
{
    if ((pApplication && !activeApp()) || callbacks == NULL || callbacks->size < sizeof(uint32_t))
    {
        return 0U;
    }

    // 只读取调用方声明的字节范围，未提供的回调槽位保持为空。
    runtime_callbacks_t normalized = {};
    const size_t copyBytes = std::min(static_cast<size_t>(callbacks->size), sizeof(runtime_callbacks_t));
    std::memcpy(&normalized, callbacks, copyBytes);
    normalized.size = static_cast<uint32_t>(sizeof(runtime_callbacks_t));

    if (normalized.onOpen == NULL && normalized.onClose == NULL &&
        normalized.onTask == NULL && normalized.onStream == NULL &&
        normalized.onEvent == NULL && normalized.onCancel == NULL &&
        normalized.onReply == NULL)
    {
        return 0U;
    }

    try
    {
        auto entry = std::make_shared<FListenerEntry>();
        entry->callbacks = normalized;

        uint32_t id = g_nextListenerId++;
        if (id == 0U)
        {
            id = g_nextListenerId++;
        }
        entry->id = id;

        auto updated = g_listeners ? std::make_shared<ListenerList>(*g_listeners) : std::make_shared<ListenerList>();
        updated->push_back(std::move(entry));
        g_listeners = std::move(updated);
        return id;
    }
    catch (...)
    {
        return 0U;
    }
}

runtime_sdk_bool_t runtime_off(uint32_t listenerId)
{
    if ((pApplication && !activeApp()) || listenerId == 0U || !g_listeners)
    {
        return RUNTIME_SDK_FALSE;
    }

    try
    {
        auto updated = std::make_shared<ListenerList>();
        updated->reserve(g_listeners->size());
        bool removed = false;
        for (const auto &entry : *g_listeners)
        {
            if (entry->id == listenerId)
            {
                removed = true;
                continue;
            }
            updated->push_back(entry);
        }
        if (!removed)
        {
            return RUNTIME_SDK_FALSE;
        }
        g_listeners = updated->empty() ? nullptr : std::move(updated);
        return RUNTIME_SDK_TRUE;
    }
    catch (...)
    {
        return RUNTIME_SDK_FALSE;
    }
}

uint32_t runtime_event_count(uint32_t flag)
{
    FApplication *app = activeApp();
    if (app == NULL)
    {
        return 0U;
    }
    return app->taskManager()->eventService()->eventCount(flag);
}

/** 三种任务发送方式共用字段和 ID 分配规则。 */
static envelope_t buildTaskEnvelope(FTaskManager &manager, const runtime_task_options_t &options, bool expectReply)
{
    envelope_t envelope = {};
    envelope.type = ENVELOPE_MESSAGE_REQUEST;
    envelope.ctrl = expectReply ? ENVELOPE_CTRL_EXPECT_REPLY : ENVELOPE_CTRL_NONE;
    envelope.id = manager.nextId();
    envelope.flag = options.flag;
    envelope.payload = options.payload;
    envelope.payloadLen = options.payloadLen;
    return envelope;
}

uint64_t runtime_task(const runtime_task_options_t *options)
{
    FApplication *app = activeApp();
    if (app == NULL || options == NULL)
    {
        return 0ULL;
    }
    FTaskManager *taskManager = app->taskManager();
    const auto envelope = buildTaskEnvelope(*taskManager, *options, false);
    return taskManager->send(options->clientId, envelope) ? envelope.id : 0ULL;
}

uint64_t runtime_async_task(const runtime_task_options_t *options, const runtime_task_callback_t *callback, void *userData)
{
    FApplication *app = activeApp();
    if (app == NULL || options == NULL)
    {
        return 0ULL;
    }
    FTaskManager *taskManager = app->taskManager();
    const auto envelope = buildTaskEnvelope(*taskManager, *options, true);
    runtime_task_callback_t cb = (callback != NULL) ? *callback : NULL;
    return taskManager->sendAsync(options->clientId, envelope, cb, userData) ? envelope.id : 0ULL;
}

runtime_sdk_bool_t runtime_close_client(uint32_t clientId)
{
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
        return app->connectManager()->disconnectClient(clientId) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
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
    return app->connectManager()->disconnectClient(clientId) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
#endif
}

runtime_sdk_bool_t runtime_is_in_sync_wait(void)
{
    FApplication *app = activeApp();
    if (app == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    return app->taskManager()->isInSyncWait() ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_sync_task(const runtime_task_options_t *options, runtime_envelope_t **outReply)
{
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
    FTaskManager *taskManager = app->taskManager();
    const auto envelope = buildTaskEnvelope(*taskManager, *options, true);
    return taskManager->sendSync(options->clientId, envelope, outReply) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

uint64_t runtime_stream(const runtime_stream_options_t *options)
{
    FApplication *app = activeApp();
    if (app == NULL || options == NULL)
    {
        return 0ULL;
    }
    return app->taskManager()->streamService()->stream(*options, false, NULL);
}

runtime_sdk_bool_t runtime_async_stream(const runtime_stream_options_t *options, const runtime_stream_callback_t *callback, void *userData)
{
    FApplication *app = activeApp();
    if (app == NULL || options == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    runtime_stream_callback_t cb = (callback != NULL) ? *callback : NULL;
    return app->taskManager()->streamService()->asyncStream(*options, cb, userData) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_sync_stream(const runtime_stream_options_t *options, runtime_envelope_t **outReply)
{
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
    return app->taskManager()->streamService()->stream(*options, true, outReply) != 0ULL ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

void runtime_free(const void *ptr)
{
    std::free(const_cast<void *>(ptr));
}

/** 成功与错误回复共用校验和单次回复资格。 */
static runtime_sdk_bool_t replyToRequest(const runtime_reply_options_t *options, uint16_t ctrl)
{
    FApplication *app = activeApp();
    if (app == NULL || options == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    envelope_t envelope = {};
    envelope.type = ENVELOPE_MESSAGE_RESPONSE;
    envelope.ctrl = ctrl;
    envelope.seq = options->seq;
    envelope.id = options->taskId;
    envelope.payload = options->payload;
    envelope.payloadLen = options->payloadLen;
    return app->taskManager()->replyInbound(options->clientId, envelope) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_reply(const runtime_reply_options_t *options)
{
    return replyToRequest(options, ENVELOPE_CTRL_NONE);
}

runtime_sdk_bool_t runtime_reply_error(const runtime_reply_options_t *options)
{
    return replyToRequest(options, ENVELOPE_CTRL_ERROR);
}

runtime_sdk_bool_t runtime_cancel(const runtime_cancel_options_t *options)
{
    FApplication *app = activeApp();
    if (app == NULL || options == NULL || options->taskId == 0ULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    envelope_t envelope = {};
    envelope.type = ENVELOPE_MESSAGE_CANCEL;
    envelope.id = options->taskId;
    envelope.seq = options->seq;
    envelope.payload = options->payload;
    envelope.payloadLen = options->payloadLen;
    return app->taskManager()->send(options->clientId, envelope) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_event_envelopes(uint32_t flag, runtime_event_item_t **outItems, uint32_t *outCount)
{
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
    return app->taskManager()->eventService()->eventEnvelopes(flag, outItems, outCount) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_event(const runtime_event_options_t *options)
{
    FApplication *app = activeApp();
    if (app == NULL || options == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    return app->taskManager()->eventService()->emit(*options) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_async_event(const runtime_event_options_t *options, const runtime_event_callback_t *callback, void *userData)
{
    FApplication *app = activeApp();
    if (app == NULL || options == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    runtime_event_callback_t cb = (callback != NULL) ? *callback : NULL;
    return app->taskManager()->eventService()->asyncEmit(*options, cb, userData) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_sync_event(const runtime_event_options_t *options, runtime_envelope_t **outReply)
{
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
    return app->taskManager()->eventService()->syncEmit(*options, outReply) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}
