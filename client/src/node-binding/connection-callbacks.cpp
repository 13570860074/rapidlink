/** 管理监听器引用、任务与事件订阅，并将排队的消息派发给 JS。 */
#include "connection-binding.h"
#include "node-conversion.h"
#include "application/application.h"
#include "event-manager/event-manager.h"
#include "system-manager/system-manager.h"
#include "task-manager/task-manager.h"
#include <algorithm>
#include <utility>

using namespace client_node;

namespace
{
    /** RAII 管理 napi_handle_scope，防止同步长流阻塞泵事件期间 V8 handle 累积 */
    class HandleScopeGuard
    {
      public:
        explicit HandleScopeGuard(napi_env env) : m_env(env)
        {
            if (this->m_env != nullptr)
            {
                napi_open_handle_scope(this->m_env, &this->m_scope);
            }
        }
        ~HandleScopeGuard()
        {
            if (this->m_env != nullptr && this->m_scope != nullptr)
            {
                napi_close_handle_scope(this->m_env, this->m_scope);
            }
        }
        bool ok() const { return this->m_scope != nullptr; }

      private:
        napi_env m_env = nullptr;
        napi_handle_scope m_scope = nullptr;
    };

    /** 同步反调直接进入 JS，避免在阻塞栈内额外推进微任务。正常派发保留 Node 异步上下文。 */
    void invokeJs(napi_env env, napi_async_context asyncContext, bool isSync, napi_value callback, uint32_t argc = 0U,
                  napi_value *argv = nullptr)
    {
        if (env == nullptr || callback == nullptr)
        {
            return;
        }
        if (isSync == true)
        {
            napi_call_function(env, globalValue(env), callback, argc, argv, nullptr);
        }
        else
        {
            napi_make_callback(env, asyncContext, globalValue(env), callback, argc, argv, nullptr);
        }
        bool pending = false;
        if (napi_is_exception_pending(env, &pending) == napi_ok && pending)
        {
            napi_value ignored = nullptr;
            napi_get_and_clear_last_exception(env, &ignored);
        }
    }

    void retainDispatchRef()
    {
        if (Application *app = Application::instance())
        {
            if (app->systemManager() != nullptr && app->systemManager()->threadDispatchService() != nullptr)
            {
                app->systemManager()->threadDispatchService()->ref();
            }
        }
    }

    void releaseDispatchRef()
    {
        if (Application *app = Application::instance())
        {
            if (app->systemManager() != nullptr && app->systemManager()->threadDispatchService() != nullptr)
            {
                app->systemManager()->threadDispatchService()->unref();
            }
        }
    }
} // namespace

void ConnectionBinding::CallbackRef::set(napi_env targetEnv, napi_value callback)
{
    this->reset();
    if (isJsFunction(targetEnv, callback) == true &&
        napi_create_reference(targetEnv, callback, 1, &this->ref) == napi_ok)
    {
        this->env = targetEnv;
    }
}

void ConnectionBinding::CallbackRef::reset()
{
    if (this->env != nullptr && this->ref != nullptr)
    {
        napi_delete_reference(this->env, this->ref);
    }
    this->env = nullptr;
    this->ref = nullptr;
}

void ConnectionBinding::attach(TaskManager *taskManager, EventManager *eventManager)
{
    if (this->m_taskManager == taskManager && this->m_eventManager == eventManager)
    {
        return;
    }
    if (this->m_eventManager != nullptr && this->m_bindListenerId >= 0)
    {
        this->m_eventManager->removeListenerId(this->m_bindListenerId);
    }
    if (this->m_eventManager != nullptr && this->m_fastChannelStateListenerId >= 0)
    {
        this->m_eventManager->removeListenerId(this->m_fastChannelStateListenerId);
    }
    this->m_bindListenerId = -1;
    this->m_fastChannelStateListenerId = -1;
    this->m_eventManager = eventManager;
    if (this->m_eventManager != nullptr)
    {
        this->m_bindListenerId = this->m_eventManager->on(
            EEventType::kHostBridge_Bind, reinterpret_cast<void *>(&ConnectionBinding::onHostBindEvent), this);
        this->m_fastChannelStateListenerId =
            this->m_eventManager->on(EEventType::kHostBridge_FastChannelState,
                                     reinterpret_cast<void *>(&ConnectionBinding::onFastChannelStateEvent), this);
    }

    if (this->m_taskManager != nullptr)
    {
        this->m_taskManager->setCallbacks({});
    }
    this->m_taskManager = taskManager;
    if (this->m_taskManager != nullptr)
    {
        TaskManager::FTaskCallbacks callbacks = {};
        callbacks.userData = this;
        callbacks.onSyncEnter = &ConnectionBinding::onPendingMessageDispatch;
        callbacks.onHostRegistered = &ConnectionBinding::scheduleBindDispatch;
        callbacks.onClose = &ConnectionBinding::onHostCloseEvent;
        callbacks.onMessage = &ConnectionBinding::onHostMessageEvent;
        this->m_taskManager->setCallbacks(callbacks);
    }
}

void ConnectionBinding::detach()
{
    if (this->m_eventManager != nullptr && this->m_bindListenerId >= 0)
    {
        this->m_eventManager->removeListenerId(this->m_bindListenerId);
    }
    if (this->m_eventManager != nullptr && this->m_fastChannelStateListenerId >= 0)
    {
        this->m_eventManager->removeListenerId(this->m_fastChannelStateListenerId);
    }
    this->m_bindListenerId = -1;
    this->m_fastChannelStateListenerId = -1;
    this->m_eventManager = nullptr;
    if (this->m_taskManager != nullptr)
    {
        this->m_taskManager->setCallbacks({});
        this->m_taskManager = nullptr;
    }
    this->m_fastChannelStateCallback.reset();
    this->m_pendingMessageClients.clear();
    this->m_hostListeners.clear();
    this->m_syncOverflow.clear();
    this->clearSyncBuffers();
    for (size_t i = 0U; i < this->m_pendingBindCallbacks.size(); ++i)
    {
        releaseDispatchRef();
    }
    if (this->m_env != nullptr)
    {
        for (const auto &entry : this->m_pendingBindCallbacks)
        {
            if (entry.first != nullptr)
            {
                napi_delete_reference(this->m_env, entry.first);
            }
        }
    }
    this->m_pendingBindCallbacks.clear();
    this->m_readyBinds.clear();
    this->m_bindDispatchPosted = false;
    this->m_readyFastChannelStates.clear();
}

napi_value ConnectionBinding::jsOnClose(napi_env env, napi_callback_info info)
{
    ConnectionBinding *self = binding(env);
    return self == nullptr ? int32Value(env, 0) : self->registerHostCallback(env, info, false);
}

napi_value ConnectionBinding::jsOnMsg(napi_env env, napi_callback_info info)
{
    ConnectionBinding *self = binding(env);
    return self == nullptr ? int32Value(env, 0) : self->registerHostCallback(env, info, true);
}

napi_value ConnectionBinding::jsOnFastChannelState(napi_env env, napi_callback_info info)
{
    size_t argc = 1U;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (ConnectionBinding *self = binding(env))
    {
        if (argc >= 1U && isJsFunction(env, argv[0]) == true)
        {
            self->m_fastChannelStateCallback.set(env, argv[0]);
        }
        else
        {
            self->m_fastChannelStateCallback.reset();
        }
    }
    return undefinedValue(env);
}

bool ConnectionBinding::isWaitingSync() const
{
    return this->m_taskManager != nullptr && this->m_taskManager->isWaitingSync() == true;
}

napi_value ConnectionBinding::registerHostCallback(napi_env env, napi_callback_info info, bool isMessage)
{
    size_t argc = 2U;
    napi_value argv[2] = {nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    uint32_t clientId = 0U;
    if (argc < 2U || getUint32(env, argv[0], clientId) == false || clientId == 0U)
    {
        return int32Value(env, 0);
    }
    HostListeners &listeners = this->m_hostListeners[clientId];
    CallbackRef &callback = isMessage == true ? listeners.message : listeners.close;
    callback.set(env, argv[1]);
    if (isMessage && callback.ref != nullptr && !listeners.pendingMessages.empty())
    {
        this->m_pendingMessageClients.push_back(clientId);
        if (this->m_pendingMessageClients.size() == 1U)
        {
            Application::instance()->systemManager()->threadDispatchService()->post(
                &ConnectionBinding::onPendingMessageDispatch, this);
        }
    }
    return int32Value(env, callback.ref != nullptr ? static_cast<int>(clientId) : 0);
}

/** 握手未完成时保留 JS 回调引用，探测连接与正式连接使用不同的交付条件。 */
napi_ref ConnectionBinding::trackBindCallback(napi_env env, napi_value callback, bool isProbe)
{
    napi_ref ref = nullptr;
    if (isJsFunction(env, callback) == true && napi_create_reference(env, callback, 1, &ref) == napi_ok &&
        ref != nullptr)
    {
        this->m_pendingBindCallbacks.emplace(ref, isProbe);
        retainDispatchRef();
        return ref;
    }
    return nullptr;
}

void ConnectionBinding::onHostBindEvent(void *userData, uintptr_t token, uint32_t clientId, const HostAppInfo *app)
{
    ConnectionBinding *self = static_cast<ConnectionBinding *>(userData);
    if (self == nullptr || self->m_env == nullptr || token == 0U)
    {
        return;
    }
    napi_ref callbackRef = reinterpret_cast<napi_ref>(token);
    auto pendingIt = self->m_pendingBindCallbacks.find(callbackRef);
    if (pendingIt != self->m_pendingBindCallbacks.end() && !pendingIt->second && clientId != 0U && app != nullptr)
    {
        self->m_hostListeners[clientId].open = true;
    }
    ReadyBind item;
    item.token = token;
    item.clientId = clientId;
    if (app != nullptr)
    {
        item.hasApp = true;
        item.app = *app;
    }
    self->m_readyBinds.push_back(std::move(item));
    scheduleBindDispatch(self);
}

void ConnectionBinding::scheduleBindDispatch(void *userData)
{
    auto *self = static_cast<ConnectionBinding *>(userData);
    if (self->m_readyBinds.empty() || self->m_bindDispatchPosted)
    {
        return;
    }
    if (Application *application = Application::instance())
    {
        if (application->systemManager() != nullptr && application->systemManager()->threadDispatchService() != nullptr)
        {
            self->m_bindDispatchPosted = true;
            application->systemManager()->threadDispatchService()->post(&ConnectionBinding::onBindDispatch, self);
        }
    }
}

/** 逐个检查已完成的握手。只有对应连接的协议登记及已到达的通道状态都就绪，才能交给 JS。 */
void ConnectionBinding::onBindDispatch(void *userData)
{
    ConnectionBinding *self = static_cast<ConnectionBinding *>(userData);
    if (self == nullptr || self->m_env == nullptr)
    {
        return;
    }
    self->m_bindDispatchPosted = false;

    std::deque<ReadyBind> batch;
    batch.swap(self->m_readyBinds);
    while (batch.empty() == false && self->m_env != nullptr)
    {
        ReadyBind item = std::move(batch.front());
        batch.pop_front();

        napi_ref callbackRef = reinterpret_cast<napi_ref>(item.token);
        auto it = self->m_pendingBindCallbacks.find(callbackRef);
        if (it == self->m_pendingBindCallbacks.end())
        {
            continue;
        }
        if (!it->second && item.hasApp)
        {
            if (self->m_taskManager == nullptr || !self->m_hostListeners.count(item.clientId))
            {
                // 绑定结果排队期间，远端可能已断开。
                item.clientId = 0U;
                item.hasApp = false;
            }
            else if (!self->m_taskManager->isHostRegistered(item.clientId) ||
                     std::any_of(self->m_readyFastChannelStates.begin(), self->m_readyFastChannelStates.end(),
                                 [&](const ReadyFastChannelState &state) { return state.clientId == item.clientId; }))
            {
                // 本轮 Bind 可能包含后来完成的握手。等本连接的登记或状态通知完成再派发。
                // WebSocket 回退无需等待快通道激活。
                self->m_readyBinds.push_back(std::move(item));
                continue;
            }
        }
        self->m_pendingBindCallbacks.erase(it);
        // JS 回调可能销毁并重建 Application。必须在进入 JS 前归还本次握手的保活引用。
        releaseDispatchRef();

        HandleScopeGuard scope(self->m_env);
        if (scope.ok() == false)
        {
            napi_delete_reference(self->m_env, callbackRef);
            continue;
        }
        napi_value callback = nullptr;
        napi_get_reference_value(self->m_env, callbackRef, &callback);
        napi_delete_reference(self->m_env, callbackRef);
        if (callback != nullptr)
        {
            napi_value argv[2] = {
                uint32Value(self->m_env, item.clientId),
                item.hasApp == false ? nullValue(self->m_env) : hostAppToJs(self->m_env, item.app),
            };
            self->bumpJsCallbackEpoch();
            invokeJs(self->m_env, self->m_asyncContext, self->isWaitingSync(), callback, 2U, argv);
        }
    }
}

void ConnectionBinding::onFastChannelStateEvent(void *userData, uint32_t clientId, bool active)
{
    ConnectionBinding *self = static_cast<ConnectionBinding *>(userData);
    if (self == nullptr || self->m_env == nullptr || clientId == 0U)
    {
        return;
    }
    self->m_readyFastChannelStates.push_back(ReadyFastChannelState{clientId, active});
    if (Application *application = Application::instance())
    {
        if (application->systemManager() != nullptr && application->systemManager()->threadDispatchService() != nullptr)
        {
            application->systemManager()->threadDispatchService()->post(&ConnectionBinding::onFastChannelStateDispatch,
                                                                        self);
        }
    }
}

void ConnectionBinding::onFastChannelStateDispatch(void *userData)
{
    ConnectionBinding *self = static_cast<ConnectionBinding *>(userData);
    if (self == nullptr || self->m_env == nullptr || self->m_readyFastChannelStates.empty())
    {
        return;
    }

    std::deque<ReadyFastChannelState> batch;
    batch.swap(self->m_readyFastChannelStates);
    while (batch.empty() == false && self->m_env != nullptr)
    {
        const ReadyFastChannelState item = batch.front();
        batch.pop_front();
        if (self->m_fastChannelStateCallback.ref == nullptr)
        {
            continue;
        }
        HandleScopeGuard scope(self->m_env);
        if (scope.ok() == false)
        {
            continue;
        }
        napi_value callback = nullptr;
        napi_get_reference_value(self->m_env, self->m_fastChannelStateCallback.ref, &callback);
        if (callback != nullptr)
        {
            napi_value argv[2] = {
                uint32Value(self->m_env, item.clientId),
                booleanValue(self->m_env, item.active),
            };
            self->bumpJsCallbackEpoch();
            invokeJs(self->m_env, self->m_asyncContext, self->isWaitingSync(), callback, 2U, argv);
        }
    }
    scheduleBindDispatch(self);
}

void ConnectionBinding::onHostCloseEvent(void *userData, uint32_t clientId)
{
    ConnectionBinding *self = static_cast<ConnectionBinding *>(userData);
    if (self == nullptr || self->m_env == nullptr)
    {
        return;
    }
    // 仍在等待的绑定也要以失败结算。
    scheduleBindDispatch(self);
    HandleScopeGuard scope(self->m_env);
    if (scope.ok() == false)
    {
        self->m_hostListeners.erase(clientId);
        return;
    }
    auto it = self->m_hostListeners.find(clientId);
    if (it == self->m_hostListeners.end())
    {
        return;
    }
    napi_value closeCallback = nullptr;
    if (it->second.close.env != nullptr && it->second.close.ref != nullptr)
    {
        napi_get_reference_value(it->second.close.env, it->second.close.ref, &closeCallback);
    }
    self->m_hostListeners.erase(it);
    if (closeCallback != nullptr)
    {
        self->bumpJsCallbackEpoch();
        invokeJs(self->m_env, self->m_asyncContext, self->isWaitingSync(), closeCallback);
    }
}

/** 监听器可能尚未安装。先保存早到的帧，直到 JS 绑定完成后再按序派发。 */
void ConnectionBinding::onHostMessageEvent(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len)
{
    ConnectionBinding *self = static_cast<ConnectionBinding *>(userData);
    if (self == nullptr || self->m_env == nullptr || data == nullptr || len == 0U)
    {
        return;
    }
    auto it = self->m_hostListeners.find(clientId);
    if (it == self->m_hostListeners.end())
    {
        return;
    }
    if (it->second.message.ref != nullptr && it->second.pendingMessages.empty())
    {
        self->deliverMessage(it->second.message.ref, data, len);
    }
    else if (it->second.open)
    {
        /** 挂接监听器时统一安排派发，后到帧不能越过暂存的首批消息。 */
        it->second.pendingMessages.emplace_back(data, data + len);
    }
}

void ConnectionBinding::deliverMessage(napi_ref listener, const uint8_t *data, uint32_t len)
{
    HandleScopeGuard scope(this->m_env);
    napi_value callback = nullptr;
    if (scope.ok() && napi_get_reference_value(this->m_env, listener, &callback) == napi_ok && callback != nullptr)
    {
        napi_value arg = bytesToJs(this->m_env, data, len);
        this->bumpJsCallbackEpoch();
        invokeJs(this->m_env, this->m_asyncContext, this->isWaitingSync(), callback, 1U, &arg);
    }
}

/** 逐连接派发握手期间积压的帧，每次进入 JS 后都要重新确认连接仍然存在。 */
void ConnectionBinding::onPendingMessageDispatch(void *userData)
{
    ConnectionBinding *self = static_cast<ConnectionBinding *>(userData);
    while (!self->m_pendingMessageClients.empty())
    {
        auto it = self->m_hostListeners.find(self->m_pendingMessageClients.front());
        if (it == self->m_hostListeners.end() || it->second.message.ref == nullptr ||
            it->second.pendingMessages.empty())
        {
            self->m_pendingMessageClients.pop_front();
            continue;
        }
        /** 只摘当前帧。回调可关闭当前连接、销毁客户端，或再次进入同步等待。 */
        auto &messages = it->second.pendingMessages;
        auto msg = std::move(messages.front());
        messages.pop_front();
        self->deliverMessage(it->second.message.ref, msg.data(), static_cast<uint32_t>(msg.size()));
    }
}
