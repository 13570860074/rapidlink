#include "runtime-sdk.h"
#include "envelope.h"
#include "runtime-internal.h"
#include "application/application.h"
#include "FHostRegistry.h"
#include "task-manager/task-manager.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "FEvent.h"

using namespace runtime;

namespace
{
    /** 初始化前缓存的宿主配置（仅主线程访问） */
    std::string g_hostType;
    std::string g_domain = "default";
    std::vector<uint8_t> g_hostData;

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
                    this->callbacks.onDispose(this->callbacks.userData);
                }
                catch (...)
                {
                }
            }
        }
    };
    using ListenerList = std::vector<std::shared_ptr<FListenerEntry>>;
    std::shared_ptr<const ListenerList> g_listeners;
    uint32_t g_nextListenerId = 1U;
    uint32_t g_dispatchDepth = 0U;
    std::vector<std::shared_ptr<const ListenerList>> g_deferredListenerReleases;

    void replaceListeners(std::shared_ptr<const ListenerList> next)
    {
        if (g_dispatchDepth > 0U && g_listeners)
        {
            g_deferredListenerReleases.push_back(std::move(g_listeners));
        }
        g_listeners = std::move(next);
    }

    template <typename TFn>
    void dispatchListeners(TFn &&invoke)
    {
        const ListenerList *listeners = g_listeners.get();
        if (listeners == nullptr)
        {
            return;
        }
        ++g_dispatchDepth;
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
        if (--g_dispatchDepth == 0U && !g_deferredListenerReleases.empty())
        {
            std::vector<std::shared_ptr<const ListenerList>> toRelease;
            toRelease.swap(g_deferredListenerReleases);
        }
    }
}

uint32_t runtime_abi_version(void)
{
    return RUNTIME_SDK_ABI_VERSION;
}

uint32_t runtime_envelope_version(void)
{
    return envelope_proto_version();
}

runtime_sdk_bool_t runtime_init_ex(const runtime_init_options_t *options)
{
    runtime_init_options_t normalized = {};
    normalized.size = static_cast<uint32_t>(sizeof(normalized));
    normalized.dispatchMode = RUNTIME_DISPATCH_PLATFORM;

    bool hasDomainOption = false;
    bool hasHostDataOption = false;
    if (options != NULL)
    {
        if (options->size < sizeof(uint32_t))
        {
            return RUNTIME_SDK_FALSE;
        }
        const size_t copyBytes = std::min(static_cast<size_t>(options->size), sizeof(runtime_init_options_t));
        std::memcpy(&normalized, options, copyBytes);
        normalized.size = static_cast<uint32_t>(sizeof(normalized));
        hasDomainOption = (options->size >= offsetof(runtime_init_options_t, domain) + sizeof(normalized.domain));
        hasHostDataOption = (options->size >= offsetof(runtime_init_options_t, hostDataLen) + sizeof(normalized.hostDataLen));
    }

    if (normalized.dispatchMode > RUNTIME_DISPATCH_OWNED)
    {
        return RUNTIME_SDK_FALSE;
    }
    if (hasHostDataOption && normalized.hostDataLen > 0U &&
        (normalized.hostData == NULL || normalized.hostDataLen > rapidlink::kMaxHostDataSize))
    {
        return RUNTIME_SDK_FALSE;
    }

    if (pApplication != NULL)
    {
        FThreadDispatchService *dispatch = pApplication->systemManager()->threadDispatchService();
        if (options != NULL && (dispatch == NULL || dispatch->mode() != normalized.dispatchMode))
        {
            return RUNTIME_SDK_FALSE;
        }
        if (hasDomainOption && normalized.domain != NULL)
        {
            g_domain = rapidlink::normalizeDomain(normalized.domain);
            pApplication->hostManager()->setDomain(g_domain.c_str());
        }
        if (normalized.hostType != NULL && normalized.hostType[0] != '\0')
        {
            g_hostType = normalized.hostType;
            pApplication->hostManager()->setHostType(normalized.hostType);
        }
        if (hasHostDataOption && (normalized.hostData != NULL || normalized.hostDataLen == 0U))
        {
            if (normalized.hostData != NULL || normalized.hostDataLen > 0U)
            {
                g_hostData.assign(normalized.hostData, normalized.hostData + normalized.hostDataLen);
                pApplication->hostManager()->setHostData(normalized.hostData, normalized.hostDataLen);
            }
        }
        return RUNTIME_SDK_TRUE;
    }

    if (!FThreadDispatchService::isModeSupported(normalized.dispatchMode))
    {
        return RUNTIME_SDK_FALSE;
    }

    if (normalized.hostType != NULL && normalized.hostType[0] != '\0')
    {
        g_hostType = normalized.hostType;
    }
    if (hasDomainOption && normalized.domain != NULL)
    {
        g_domain = rapidlink::normalizeDomain(normalized.domain);
    }
    if (hasHostDataOption && normalized.hostData != NULL && normalized.hostDataLen > 0U)
    {
        g_hostData.assign(normalized.hostData, normalized.hostData + normalized.hostDataLen);
    }

    FThreadDispatchConfig dispatchConfig;
    dispatchConfig.mode = normalized.dispatchMode;
    if (normalized.dispatchMode == RUNTIME_DISPATCH_EXTERNAL)
    {
        dispatchConfig.onWakeup = normalized.onWakeup;
        dispatchConfig.wakeupUserData = normalized.wakeupUserData;
    }

    try
    {
        pApplication = new FApplication(dispatchConfig, g_hostType, g_domain, g_hostData);
        pApplication->onInit();
        return RUNTIME_SDK_TRUE;
    }
    catch (...)
    {
        if (pApplication != NULL)
        {
            delete pApplication;
            pApplication = NULL;
        }
        return RUNTIME_SDK_FALSE;
    }
}

runtime_sdk_bool_t runtime_init(void)
{
    return runtime_init_ex(NULL);
}

runtime_sdk_bool_t runtime_set_host_type(const char *hostType)
{
    if (hostType == NULL || hostType[0] == '\0')
    {
        return RUNTIME_SDK_FALSE;
    }
    g_hostType = hostType;
    if (pApplication != NULL)
    {
        pApplication->hostManager()->setHostType(hostType);
    }
    return RUNTIME_SDK_TRUE;
}

runtime_sdk_bool_t runtime_set_domain(const char *domain)
{
    g_domain = rapidlink::normalizeDomain(domain == NULL ? "" : domain);
    if (pApplication != NULL)
    {
        pApplication->hostManager()->setDomain(g_domain.c_str());
    }
    return RUNTIME_SDK_TRUE;
}

runtime_sdk_bool_t runtime_set_host_data(const uint8_t *data, uint32_t dataLen)
{
    if (dataLen > rapidlink::kMaxHostDataSize || (dataLen > 0U && data == NULL))
    {
        return RUNTIME_SDK_FALSE;
    }
    if (dataLen == 0U)
    {
        g_hostData.clear();
    }
    else
    {
        g_hostData.assign(data, data + dataLen);
    }
    if (pApplication != NULL)
    {
        return pApplication->hostManager()->setHostData(data, dataLen) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
    }
    return RUNTIME_SDK_TRUE;
}

int32_t runtime_get_bound_port(void)
{
    if (pApplication == NULL || pApplication->connectManager() == NULL ||
        pApplication->connectManager()->hostConnectService() == NULL)
    {
        return 0;
    }
    return static_cast<int32_t>(pApplication->connectManager()->hostConnectService()->port());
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
    const std::vector<rapidlink::HostRecord> records =
        (pApplication != NULL && pApplication->hostManager() != NULL && pApplication->hostManager()->runtimeHostService() != NULL)
            ? pApplication->hostManager()->runtimeHostService()->listHosts()
            : FRuntimeHostService::listHosts(g_domain);
    if (records.empty())
    {
        return RUNTIME_SDK_TRUE;
    }

    size_t totalBytes = records.size() * sizeof(runtime_host_info_t);
    for (size_t i = 0U; i < records.size(); ++i)
    {
        totalBytes += records[i].hostType.size() + 1U;
        totalBytes += records[i].domain.size() + 1U;
        totalBytes += records[i].hostData.size();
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
        items[i].hostDataLen = static_cast<uint32_t>(rec.hostData.size());

        char *typeDst = reinterpret_cast<char *>(cursor);
        if (!rec.hostType.empty())
        {
            std::memcpy(typeDst, rec.hostType.data(), rec.hostType.size());
        }
        typeDst[rec.hostType.size()] = '\0';
        items[i].hostType = typeDst;
        cursor += rec.hostType.size() + 1U;

        char *domDst = reinterpret_cast<char *>(cursor);
        if (!rec.domain.empty())
        {
            std::memcpy(domDst, rec.domain.data(), rec.domain.size());
        }
        domDst[rec.domain.size()] = '\0';
        items[i].domain = domDst;
        cursor += rec.domain.size() + 1U;

        if (!rec.hostData.empty())
        {
            std::memcpy(cursor, rec.hostData.data(), rec.hostData.size());
            items[i].hostData = cursor;
            cursor += rec.hostData.size();
        }
        else
        {
            items[i].hostData = NULL;
        }
    }

    *outHosts = items;
    *outCount = static_cast<uint32_t>(records.size());
    return RUNTIME_SDK_TRUE;
#endif
}

void runtime_destroy(void)
{
    FThreadDispatchService::requestGlobalStop();
    std::shared_ptr<const ListenerList> oldListeners = g_listeners;
    replaceListeners(nullptr);
    if (pApplication != NULL)
    {
        delete pApplication;
        pApplication = NULL;
    }
    g_hostType.clear();
    g_domain = "default";
    g_hostData.clear();
    oldListeners.reset();
}

runtime_sdk_bool_t runtime_poll(void)
{
    if (pApplication == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    FThreadDispatchService *dispatch = pApplication->systemManager()->threadDispatchService();
    if (dispatch == NULL || dispatch->mode() != RUNTIME_DISPATCH_EXTERNAL || !dispatch->isOwnerThread())
    {
        return RUNTIME_SDK_FALSE;
    }

    bool hadActivity = false;
    if (pApplication->connectManager()->hostConnectService()->poll())
    {
        hadActivity = true;
    }
    if (pApplication == NULL)
    {
        return hadActivity ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
    }
    if (pApplication->systemManager()->threadDispatchService()->poll())
    {
        hadActivity = true;
    }
    if (pApplication == NULL)
    {
        return hadActivity ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
    }
    if (pApplication->taskManager()->flush())
    {
        hadActivity = true;
    }
    return hadActivity ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_run(void)
{
    if (pApplication == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    FThreadDispatchService *dispatch = pApplication->systemManager()->threadDispatchService();
    if (dispatch == NULL || !dispatch->beginRun())
    {
        return RUNTIME_SDK_FALSE;
    }

    for (;;)
    {
        if (pApplication == NULL)
        {
            return RUNTIME_SDK_TRUE;
        }
        pApplication->connectManager()->hostConnectService()->poll();
        if (pApplication == NULL)
        {
            return RUNTIME_SDK_TRUE;
        }
        pApplication->systemManager()->threadDispatchService()->process();
        if (pApplication == NULL)
        {
            return RUNTIME_SDK_TRUE;
        }
        pApplication->taskManager()->flush();
        if (pApplication == NULL)
        {
            return RUNTIME_SDK_TRUE;
        }
        if (!pApplication->systemManager()->threadDispatchService()->waitForWakeup())
        {
            break;
        }
    }

    if (pApplication != NULL)
    {
        pApplication->systemManager()->threadDispatchService()->endRun();
    }
    return RUNTIME_SDK_TRUE;
}

void runtime_stop(void)
{
    FThreadDispatchService::requestGlobalStop();
}

uint64_t runtime_next_task_id(void)
{
    if (pApplication == NULL)
    {
        return 0ULL;
    }
    return pApplication->taskManager()->nextId();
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
    dispatchListeners([clientId, envelope](const runtime_callbacks_t &cb)
                      {
        if (cb.onTask != NULL)
        {
            cb.onTask(cb.userData, clientId, envelope);
        } });
}

void runtime_dispatch_stream(uint32_t clientId, const envelope_t *envelope)
{
    if (envelope == NULL)
    {
        return;
    }
    dispatchListeners([clientId, envelope](const runtime_callbacks_t &cb)
                      {
        if (cb.onStream != NULL)
        {
            cb.onStream(cb.userData, clientId, envelope);
        } });
}

void runtime_dispatch_event(uint32_t clientId, const envelope_t *envelope)
{
    if (envelope == NULL)
    {
        return;
    }
    dispatchListeners([clientId, envelope](const runtime_callbacks_t &cb)
                      {
        if (cb.onEvent != NULL)
        {
            cb.onEvent(cb.userData, clientId, envelope);
        } });
}

void runtime_dispatch_cancel(uint32_t clientId, const envelope_t *envelope)
{
    if (envelope == NULL)
    {
        return;
    }
    dispatchListeners([clientId, envelope](const runtime_callbacks_t &cb)
                      {
        if (cb.onCancel != NULL)
        {
            cb.onCancel(cb.userData, clientId, envelope);
        } });
}

void runtime_dispatch_reply(uint32_t clientId, const envelope_t *envelope)
{
    if (envelope == NULL)
    {
        return;
    }
    dispatchListeners([clientId, envelope](const runtime_callbacks_t &cb)
                      {
        if (cb.onReply != NULL)
        {
            cb.onReply(cb.userData, clientId, envelope);
        } });
}

uint32_t runtime_on(const runtime_callbacks_t *callbacks)
{
    if (callbacks == NULL || callbacks->size < sizeof(uint32_t))
    {
        return 0U;
    }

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
        replaceListeners(std::move(updated));
        return id;
    }
    catch (...)
    {
        return 0U;
    }
}

runtime_sdk_bool_t runtime_off(uint32_t listenerId)
{
    if (listenerId == 0U || !g_listeners)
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
        if (updated->empty())
        {
            replaceListeners(nullptr);
        }
        else
        {
            replaceListeners(std::move(updated));
        }
        return RUNTIME_SDK_TRUE;
    }
    catch (...)
    {
        return RUNTIME_SDK_FALSE;
    }
}

uint32_t runtime_event_count(uint32_t flag)
{
    if (pApplication == NULL)
    {
        return 0U;
    }
    return pApplication->taskManager()->eventService()->eventCount(flag);
}

uint64_t runtime_task(const runtime_task_options_t *options)
{
    if (pApplication == NULL || options == NULL)
    {
        return 0ULL;
    }
    FTaskManager *taskManager = pApplication->taskManager();
    envelope_t envelope = {};
    envelope.type = ENVELOPE_MESSAGE_REQUEST;
    envelope.ctrl = ENVELOPE_CTRL_NONE;
    envelope.id = taskManager->nextId();
    envelope.flag = options->flag;
    envelope.payload = options->payload;
    envelope.payloadLen = options->payloadLen;
    return taskManager->send(options->clientId, envelope) ? envelope.id : 0ULL;
}

runtime_sdk_bool_t runtime_async_task(const runtime_task_options_t *options, const runtime_task_callback_t *callback, void *userData)
{
    if (pApplication == NULL || options == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    FTaskManager *taskManager = pApplication->taskManager();
    envelope_t envelope = {};
    envelope.type = ENVELOPE_MESSAGE_REQUEST;
    envelope.ctrl = ENVELOPE_CTRL_EXPECT_REPLY;
    envelope.id = taskManager->nextId();
    envelope.flag = options->flag;
    envelope.payload = options->payload;
    envelope.payloadLen = options->payloadLen;
    runtime_task_callback_t cb = (callback != NULL) ? *callback : NULL;
    return taskManager->sendAsync(options->clientId, envelope, cb, userData) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_is_in_sync_wait(void)
{
    if (pApplication == NULL || pApplication->taskManager() == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    return pApplication->taskManager()->isInSyncWait() ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_sync_task(const runtime_task_options_t *options, envelope_t **outReply)
{
    if (outReply != NULL)
    {
        *outReply = NULL;
    }
    if (pApplication == NULL || options == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    FTaskManager *taskManager = pApplication->taskManager();
    envelope_t envelope = {};
    envelope.type = ENVELOPE_MESSAGE_REQUEST;
    envelope.ctrl = ENVELOPE_CTRL_EXPECT_REPLY;
    envelope.id = taskManager->nextId();
    envelope.flag = options->flag;
    envelope.payload = options->payload;
    envelope.payloadLen = options->payloadLen;
    return taskManager->sendSync(options->clientId, envelope, outReply) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

uint64_t runtime_stream(const runtime_stream_options_t *options)
{
    if (pApplication == NULL || options == NULL)
    {
        return 0ULL;
    }
    return pApplication->taskManager()->streamService()->stream(*options, false, NULL);
}

runtime_sdk_bool_t runtime_async_stream(const runtime_stream_options_t *options, const runtime_stream_callback_t *callback, void *userData)
{
    if (pApplication == NULL || options == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    runtime_stream_callback_t cb = (callback != NULL) ? *callback : NULL;
    return pApplication->taskManager()->streamService()->asyncStream(*options, cb, userData) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_sync_stream(const runtime_stream_options_t *options, envelope_t **outReply)
{
    if (outReply != NULL)
    {
        *outReply = NULL;
    }
    if (pApplication == NULL || options == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    return pApplication->taskManager()->streamService()->stream(*options, true, outReply) != 0ULL ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

void runtime_free(const void *ptr)
{
    std::free(const_cast<void *>(ptr));
}

runtime_sdk_bool_t runtime_reply(const runtime_reply_options_t *options)
{
    if (pApplication == NULL || options == NULL || options->taskId == 0ULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    envelope_t envelope = {};
    envelope.type = ENVELOPE_MESSAGE_RESPONSE;
    envelope.seq = options->seq;
    envelope.id = options->taskId;
    envelope.payload = options->payload;
    envelope.payloadLen = options->payloadLen;
    return pApplication->taskManager()->send(options->clientId, envelope) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_cancel(const runtime_cancel_options_t *options)
{
    if (pApplication == NULL || options == NULL || options->taskId == 0ULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    envelope_t envelope = {};
    envelope.type = ENVELOPE_MESSAGE_CANCEL;
    envelope.id = options->taskId;
    envelope.payload = options->payload;
    envelope.payloadLen = options->payloadLen;
    return pApplication->taskManager()->send(options->clientId, envelope) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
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
    if (pApplication == NULL || outItems == NULL || outCount == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    return pApplication->taskManager()->eventService()->eventEnvelopes(flag, outItems, outCount) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_event(const runtime_event_options_t *options)
{
    if (pApplication == NULL || options == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    return pApplication->taskManager()->eventService()->emit(*options) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_async_event(const runtime_event_options_t *options, const runtime_event_callback_t *callback, void *userData)
{
    if (pApplication == NULL || options == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    runtime_event_callback_t cb = (callback != NULL) ? *callback : NULL;
    return pApplication->taskManager()->eventService()->asyncEmit(*options, cb, userData) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}

runtime_sdk_bool_t runtime_sync_event(const runtime_event_options_t *options, envelope_t **outReply)
{
    if (outReply != NULL)
    {
        *outReply = NULL;
    }
    if (pApplication == NULL || options == NULL)
    {
        return RUNTIME_SDK_FALSE;
    }
    return pApplication->taskManager()->eventService()->syncEmit(*options, outReply) ? RUNTIME_SDK_TRUE : RUNTIME_SDK_FALSE;
}
