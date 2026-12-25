#include "connection-binding.h"

#include "host-manager/host-manager.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"
#include "event-manager/event-manager.h"
#include "system-manager/system-manager.h"
#include "task-manager/task-manager.h"

#include <cstring>
#include <string>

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

	void cleanupBinding(napi_env, void *data, void *)
	{
		ConnectionBinding *instance = static_cast<ConnectionBinding *>(data);
		if (instance != nullptr)
		{
			instance->dispose();
		}
		Application::destroy();
		delete instance;
	}

	ConnectionBinding *binding(napi_env env)
	{
		void *data = nullptr;
		return napi_get_instance_data(env, &data) == napi_ok ? static_cast<ConnectionBinding *>(data) : nullptr;
	}

	napi_value globalValue(napi_env env)
	{
		napi_value value = nullptr;
		napi_get_global(env, &value);
		return value;
	}

	napi_value undefinedValue(napi_env env)
	{
		napi_value value = nullptr;
		napi_get_undefined(env, &value);
		return value;
	}

	napi_value nullValue(napi_env env)
	{
		napi_value value = nullptr;
		napi_get_null(env, &value);
		return value;
	}

	napi_value booleanValue(napi_env env, bool value)
	{
		napi_value result = nullptr;
		napi_get_boolean(env, value, &result);
		return result;
	}

	napi_value uint32Value(napi_env env, uint32_t value)
	{
		napi_value result = nullptr;
		napi_create_uint32(env, value, &result);
		return result;
	}

	napi_value int32Value(napi_env env, int32_t value)
	{
		napi_value result = nullptr;
		napi_create_int32(env, value, &result);
		return result;
	}

	bool getUint32(napi_env env, napi_value value, uint32_t &result)
	{
		return value != nullptr && napi_get_value_uint32(env, value, &result) == napi_ok;
	}

	bool getInt64(napi_env env, napi_value value, int64_t &result)
	{
		return value != nullptr && napi_get_value_int64(env, value, &result) == napi_ok;
	}

	bool getBool(napi_env env, napi_value value, bool &result)
	{
		return value != nullptr && napi_get_value_bool(env, value, &result) == napi_ok;
	}

	bool isJsFunction(napi_env env, napi_value value)
	{
		napi_valuetype type = napi_undefined;
		return value != nullptr && napi_typeof(env, value, &type) == napi_ok && type == napi_function;
	}

	bool getMutableBytes(napi_env env, napi_value value, uint8_t *&dataOut, uint32_t &lenOut)
	{
		dataOut = nullptr;
		lenOut = 0U;
		bool isTypedArray = false;
		if (value == nullptr || napi_is_typedarray(env, value, &isTypedArray) != napi_ok || isTypedArray == false)
		{
			return false;
		}
		napi_typedarray_type type = napi_uint8_array;
		napi_value arrayBuffer = nullptr;
		size_t length = 0U;
		size_t offset = 0U;
		void *data = nullptr;
		if (napi_get_typedarray_info(env, value, &type, &length, &data, &arrayBuffer, &offset) != napi_ok ||
			(type != napi_uint8_array && type != napi_uint8_clamped_array) ||
			length == 0U || length > 0xffffffffU)
		{
			return false;
		}
		dataOut = static_cast<uint8_t *>(data);
		lenOut = static_cast<uint32_t>(length);
		return true;
	}

	bool getBytes(napi_env env, napi_value value, const uint8_t *&dataOut, uint32_t &lenOut)
	{
		uint8_t *mutableData = nullptr;
		if (!getMutableBytes(env, value, mutableData, lenOut))
		{
			dataOut = nullptr;
			return false;
		}
		dataOut = mutableData;
		return true;
	}

	napi_value bytesToJs(napi_env env, const uint8_t *data, uint32_t len)
	{
		napi_value arrayBuffer = nullptr;
		void *target = nullptr;
		napi_create_arraybuffer(env, static_cast<size_t>(len), &target, &arrayBuffer);
		if (target != nullptr && data != nullptr && len > 0U)
		{
			std::memcpy(target, data, static_cast<size_t>(len));
		}
		napi_value result = nullptr;
		napi_create_typedarray(env, napi_uint8_array, static_cast<size_t>(len), arrayBuffer, 0, &result);
		return result;
	}

	/** 将握手得到的 HostAppInfo（含 hostData）转为 JS 对象 */
	napi_value hostAppToJs(napi_env env, const HostAppInfo &app)
	{
		napi_value obj = nullptr;
		napi_create_object(env, &obj);
		napi_value typeVal = nullptr;
		napi_create_string_utf8(env, app.hostType.c_str(), app.hostType.size(), &typeVal);

		napi_set_named_property(env, obj, "hostPort", int32Value(env, app.hostPort));
		napi_set_named_property(env, obj, "hostType", typeVal);
		napi_set_named_property(env, obj, "processId", uint32Value(env, app.processId));
		napi_set_named_property(env, obj, "envelopeProtoVersion", uint32Value(env, app.envelopeProtoVersion));
		napi_set_named_property(
			env,
			obj,
			"hostData",
			bytesToJs(
				env,
				app.hostData.empty() ? nullptr : app.hostData.data(),
				static_cast<uint32_t>(app.hostData.size())));
		return obj;
	}

	void invokeJs(napi_env env, napi_async_context asyncContext, bool isSync,
				  napi_value callback, uint32_t argc = 0U, napi_value *argv = nullptr)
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
}

void ConnectionBinding::CallbackRef::set(napi_env targetEnv, napi_value callback)
{
	this->reset();
	if (isJsFunction(targetEnv, callback) == true && napi_create_reference(targetEnv, callback, 1, &this->ref) == napi_ok)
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

ConnectionBinding::ConnectionBinding() = default;

ConnectionBinding::~ConnectionBinding()
{
	this->dispose();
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
		this->m_fastChannelStateListenerId = this->m_eventManager->on(
			EEventType::kHostBridge_FastChannelState, reinterpret_cast<void *>(&ConnectionBinding::onFastChannelStateEvent), this);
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
	this->m_hostListeners.clear();
	this->m_syncOverflow.clear();
	this->clearSyncBuffers();
	for (size_t i = 0U; i < this->m_pendingBindCallbacks.size(); ++i)
	{
		releaseDispatchRef();
	}
	if (this->m_env != nullptr)
	{
		for (napi_ref ref : this->m_pendingBindCallbacks)
		{
			if (ref != nullptr)
			{
				napi_delete_reference(this->m_env, ref);
			}
		}
	}
	this->m_pendingBindCallbacks.clear();
	this->m_readyBinds.clear();
	this->m_readyFastChannelStates.clear();
}

void ConnectionBinding::dispose()
{
	this->detach();
	if (this->m_env != nullptr && this->m_asyncContext != nullptr)
	{
		napi_async_destroy(this->m_env, this->m_asyncContext);
	}
	this->m_asyncContext = nullptr;
	this->m_env = nullptr;
}

napi_value ConnectionBinding::jsInit(napi_env env, napi_callback_info)
{
	uv_loop_t *loop = nullptr;
	if (napi_get_uv_event_loop(env, &loop) == napi_ok && loop != nullptr)
	{
		Application *app = Application::instance();
		app->onInit(loop);
		if (ConnectionBinding *self = binding(env))
		{
			self->attach(app->taskManager(), app->eventManager());
		}
	}
	return undefinedValue(env);
}

napi_value ConnectionBinding::jsDestroy(napi_env env, napi_callback_info)
{
	if (ConnectionBinding *self = binding(env))
	{
		self->detach();
	}
	Application::destroy();
	return undefinedValue(env);
}

napi_value ConnectionBinding::jsBindChannel(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = {nullptr, nullptr, nullptr};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	uint32_t port = 0U;
	bool probe = false;
	ConnectionBinding *self = binding(env);
	Application *app = Application::instance();
	if (argc < 2 || self == nullptr || app == nullptr || app->connectManager() == nullptr ||
		app->connectManager()->hostConnectService() == nullptr || getUint32(env, argv[0], port) == false)
	{
		if (argc >= 2 && isJsFunction(env, argv[1]) == true)
		{
			napi_value cbArgv[2] = {uint32Value(env, 0U), nullValue(env)};
			napi_call_function(env, globalValue(env), argv[1], 2U, cbArgv, nullptr);
		}
		return undefinedValue(env);
	}
	if (argc >= 3)
	{
		getBool(env, argv[2], probe);
	}
	napi_ref cbRef = self->trackBindCallback(env, argv[1]);
	app->connectManager()->hostConnectService()->bind(port, reinterpret_cast<uintptr_t>(cbRef), probe);
	return undefinedValue(env);
}

napi_value ConnectionBinding::jsCloseChannel(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = {nullptr};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	uint32_t clientId = 0U;
	Application *app = Application::instance();
	if (argc > 0 && app != nullptr && app->connectManager() != nullptr &&
		app->connectManager()->hostConnectService() != nullptr && getUint32(env, argv[0], clientId) == true)
	{
		app->connectManager()->hostConnectService()->close(clientId);
	}
	return undefinedValue(env);
}

napi_value ConnectionBinding::jsSendMsg(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = {nullptr, nullptr};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	uint32_t clientId = 0U;
	const uint8_t *data = nullptr;
	uint32_t len = 0U;
	ConnectionBinding *self = binding(env);
	if (argc < 2 || self == nullptr || self->m_taskManager == nullptr ||
		getUint32(env, argv[0], clientId) == false || getBytes(env, argv[1], data, len) == false)
	{
		return booleanValue(env, false);
	}
	return booleanValue(env, self->m_taskManager->send(clientId, data, len));
}

napi_value ConnectionBinding::jsSendSync(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = {nullptr, nullptr};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	uint32_t clientId = 0U;
	const uint8_t *data = nullptr;
	uint32_t len = 0U;
	ConnectionBinding *self = binding(env);
	if (argc < 2 || self == nullptr || self->m_taskManager == nullptr ||
		getUint32(env, argv[0], clientId) == false || getBytes(env, argv[1], data, len) == false)
	{
		return nullValue(env);
	}

	std::vector<uint8_t> reply;
	const bool ok = self->m_taskManager->sendSync(clientId, data, len, reply);

	bool pendingException = false;
	if (napi_is_exception_pending(env, &pendingException) == napi_ok && pendingException == true)
	{
		return nullptr;
	}
	return ok == true ? bytesToJs(env, reply.data(), static_cast<uint32_t>(reply.size())) : nullValue(env);
}

napi_value ConnectionBinding::jsSendSyncInto(napi_env env, napi_callback_info info)
{
	size_t argc = 4;
	napi_value argv[4] = {nullptr, nullptr, nullptr, nullptr};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	uint32_t clientId = 0U;
	const uint8_t *reqData = nullptr;
	uint32_t reqBufLen = 0U;
	uint32_t reqLen = 0U;
	uint8_t *replyData = nullptr;
	uint32_t replyCap = 0U;
	ConnectionBinding *self = binding(env);
	if (argc < 4 || self == nullptr || self->m_taskManager == nullptr ||
		getUint32(env, argv[0], clientId) == false ||
		getBytes(env, argv[1], reqData, reqBufLen) == false ||
		getUint32(env, argv[2], reqLen) == false || reqLen == 0U || reqLen > reqBufLen ||
		getMutableBytes(env, argv[3], replyData, replyCap) == false)
	{
		return int32Value(env, 0);
	}

	std::vector<uint8_t> overflow;
	const int32_t written = self->m_taskManager->sendSyncInto(
		clientId, reqData, reqLen, replyData, replyCap, overflow);

	bool pendingException = false;
	if (napi_is_exception_pending(env, &pendingException) == napi_ok && pendingException == true)
	{
		return nullptr;
	}
	if (written < 0)
	{
		self->m_syncOverflow.swap(overflow);
	}
	return int32Value(env, written);
}

void ConnectionBinding::clearSyncBuffers()
{
	if (this->m_env != nullptr)
	{
		if (this->m_syncReqRef != nullptr)
		{
			napi_delete_reference(this->m_env, this->m_syncReqRef);
		}
		if (this->m_syncReplyRef != nullptr)
		{
			napi_delete_reference(this->m_env, this->m_syncReplyRef);
		}
	}
	this->m_syncReqRef = nullptr;
	this->m_syncReplyRef = nullptr;
	this->m_syncReqData = nullptr;
	this->m_syncReqCap = 0U;
	this->m_syncReplyData = nullptr;
	this->m_syncReplyCap = 0U;
}

napi_value ConnectionBinding::jsRegisterSyncBuffers(napi_env env, napi_callback_info info)
{
	ConnectionBinding *self = binding(env);
	if (self == nullptr)
	{
		return booleanValue(env, false);
	}
	self->clearSyncBuffers();

	size_t argc = 2U;
	napi_value argv[2] = {nullptr, nullptr};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	const uint8_t *reqData = nullptr;
	uint32_t reqCap = 0U;
	uint8_t *replyData = nullptr;
	uint32_t replyCap = 0U;
	if (argc < 2U ||
		getBytes(env, argv[0], reqData, reqCap) == false ||
		getMutableBytes(env, argv[1], replyData, replyCap) == false)
	{
		return booleanValue(env, false);
	}

	napi_ref reqRef = nullptr;
	napi_ref replyRef = nullptr;
	if (napi_create_reference(env, argv[0], 1, &reqRef) != napi_ok || reqRef == nullptr)
	{
		return booleanValue(env, false);
	}
	if (napi_create_reference(env, argv[1], 1, &replyRef) != napi_ok || replyRef == nullptr)
	{
		napi_delete_reference(env, reqRef);
		return booleanValue(env, false);
	}

	self->m_syncReqRef = reqRef;
	self->m_syncReplyRef = replyRef;
	self->m_syncReqData = reqData;
	self->m_syncReqCap = reqCap;
	self->m_syncReplyData = replyData;
	self->m_syncReplyCap = replyCap;
	return booleanValue(env, true);
}

napi_value ConnectionBinding::jsSendSyncFast(napi_env env, napi_callback_info info)
{
	size_t argc = 4U;
	napi_value argv[4] = {nullptr, nullptr, nullptr, nullptr};
	napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
	uint32_t clientId = 0U;
	uint32_t reqLen = 0U;
	int64_t taskId = 0;
	uint32_t frameVersion = 0U;
	ConnectionBinding *self = binding(env);
	if (argc < 4U || self == nullptr || self->m_taskManager == nullptr ||
		self->m_syncReqData == nullptr || self->m_syncReplyData == nullptr ||
		getUint32(env, argv[0], clientId) == false ||
		getUint32(env, argv[1], reqLen) == false || reqLen < 32U || reqLen > self->m_syncReqCap ||
		getInt64(env, argv[2], taskId) == false || taskId <= 0 ||
		getUint32(env, argv[3], frameVersion) == false)
	{
		return int32Value(env, 0);
	}

	const int32_t written = self->m_taskManager->sendSyncFast(
		clientId, self->m_syncReqData, reqLen,
		static_cast<uint64_t>(taskId), frameVersion,
		self->m_syncReplyData, self->m_syncReplyCap, self->m_syncOverflow);

	bool pendingException = false;
	if (napi_is_exception_pending(env, &pendingException) == napi_ok && pendingException == true)
	{
		return nullptr;
	}
	return int32Value(env, written);
}

napi_value ConnectionBinding::jsTakeSyncOverflow(napi_env env, napi_callback_info)
{
	ConnectionBinding *self = binding(env);
	if (self == nullptr || self->m_syncOverflow.empty())
	{
		return nullValue(env);
	}
	napi_value result = bytesToJs(env, self->m_syncOverflow.data(), static_cast<uint32_t>(self->m_syncOverflow.size()));
	self->m_syncOverflow.clear();
	return result;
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

napi_value ConnectionBinding::jsRunHostAppsString(napi_env env, napi_callback_info)
{
	Application *app = Application::instance();
	const std::string json = (app != nullptr && app->hostManager() != nullptr)
								 ? app->hostManager()->runHostAppsString()
								 : std::string("{\"magic\":\"RAPIDLINK_V1\",\"hosts\":[]}");
	napi_value result = nullptr;
	napi_create_string_utf8(env, json.c_str(), json.size(), &result);
	return result;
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
	return int32Value(env, callback.ref != nullptr ? static_cast<int>(clientId) : 0);
}

napi_ref ConnectionBinding::trackBindCallback(napi_env env, napi_value callback)
{
	napi_ref ref = nullptr;
	if (isJsFunction(env, callback) == true && napi_create_reference(env, callback, 1, &ref) == napi_ok && ref != nullptr)
	{
		this->m_pendingBindCallbacks.insert(ref);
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
	ReadyBind item;
	item.token = token;
	item.clientId = clientId;
	if (app != nullptr)
	{
		item.hasApp = true;
		item.app = *app;
	}
	self->m_readyBinds.push_back(std::move(item));
	if (Application *application = Application::instance())
	{
		if (application->systemManager() != nullptr && application->systemManager()->threadDispatchService() != nullptr)
		{
			application->systemManager()->threadDispatchService()->post(&ConnectionBinding::onBindDispatch, self);
		}
	}
}

void ConnectionBinding::onBindDispatch(void *userData)
{
	ConnectionBinding *self = static_cast<ConnectionBinding *>(userData);
	if (self == nullptr || self->m_env == nullptr || self->m_readyBinds.empty())
	{
		return;
	}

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
		self->m_pendingBindCallbacks.erase(it);

		HandleScopeGuard scope(self->m_env);
		if (scope.ok() == false)
		{
			napi_delete_reference(self->m_env, callbackRef);
			releaseDispatchRef();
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
			invokeJs(self->m_env, self->m_asyncContext, self->isWaitingSync(), callback, 2U, argv);
		}
		releaseDispatchRef();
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
			application->systemManager()->threadDispatchService()->post(&ConnectionBinding::onFastChannelStateDispatch, self);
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
			invokeJs(self->m_env, self->m_asyncContext, self->isWaitingSync(), callback, 2U, argv);
		}
	}
}

void ConnectionBinding::onHostCloseEvent(void *userData, uint32_t clientId)
{
	ConnectionBinding *self = static_cast<ConnectionBinding *>(userData);
	if (self == nullptr || self->m_env == nullptr)
	{
		return;
	}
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
		invokeJs(self->m_env, self->m_asyncContext, self->isWaitingSync(), closeCallback);
	}
}

void ConnectionBinding::onHostMessageEvent(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len)
{
	ConnectionBinding *self = static_cast<ConnectionBinding *>(userData);
	if (self == nullptr || self->m_env == nullptr || data == nullptr || len == 0U)
	{
		return;
	}
	HandleScopeGuard scope(self->m_env);
	if (scope.ok() == false)
	{
		return;
	}
	auto it = self->m_hostListeners.find(clientId);
	if (it != self->m_hostListeners.end() && it->second.message.ref != nullptr)
	{
		napi_value callback = nullptr;
		napi_get_reference_value(self->m_env, it->second.message.ref, &callback);
		if (callback != nullptr)
		{
			napi_value arg = bytesToJs(self->m_env, data, len);
			invokeJs(self->m_env, self->m_asyncContext, self->isWaitingSync(), callback, 1U, &arg);
		}
	}
}

void ConnectionBinding::define(napi_env env, napi_value exports)
{
	this->m_env = env;
	napi_value resourceName = nullptr;
	napi_create_string_utf8(env, "rapidlink.connection", NAPI_AUTO_LENGTH, &resourceName);
	napi_async_init(env, nullptr, resourceName, &this->m_asyncContext);
	napi_value connection = nullptr;
	napi_create_object(env, &connection);
	napi_property_descriptor descriptors[] = {
		{"init", nullptr, jsInit, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"destroy", nullptr, jsDestroy, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"bindChannel", nullptr, jsBindChannel, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"closeChannel", nullptr, jsCloseChannel, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"sendMsg", nullptr, jsSendMsg, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"sendSync", nullptr, jsSendSync, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"sendSyncInto", nullptr, jsSendSyncInto, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"registerSyncBuffers", nullptr, jsRegisterSyncBuffers, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"sendSyncFast", nullptr, jsSendSyncFast, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"takeSyncOverflow", nullptr, jsTakeSyncOverflow, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"onClose", nullptr, jsOnClose, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"onMsg", nullptr, jsOnMsg, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"onFastChannelState", nullptr, jsOnFastChannelState, nullptr, nullptr, nullptr, napi_default, nullptr},
		{"runHostAppsString", nullptr, jsRunHostAppsString, nullptr, nullptr, nullptr, napi_default, nullptr},
	};
	napi_define_properties(env, connection, sizeof(descriptors) / sizeof(descriptors[0]), descriptors);
	napi_set_named_property(env, exports, "connection", connection);
}

void registerConnectionApi(napi_env env, napi_value exports)
{
	uv_loop_t *loop = nullptr;
	if (napi_get_uv_event_loop(env, &loop) == napi_ok && loop != nullptr)
	{
		Application::instance()->onInit(loop);
	}
	ConnectionBinding *instance = new ConnectionBinding();
	instance->attach(Application::instance()->taskManager(), Application::instance()->eventManager());
	napi_set_instance_data(env, instance, cleanupBinding, nullptr);
	instance->define(env, exports);
}
