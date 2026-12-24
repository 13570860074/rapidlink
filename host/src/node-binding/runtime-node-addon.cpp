/** runtime_node N-API 入口：将 C++ RapidLink Host 服务端封装为 Node.js / Electron 原生扩展 */
#define NAPI_VERSION 8
#include <node_api.h>
#include <uv.h>

#include "runtime-sdk.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace
{
	struct FNodeWakeupAsync
	{
		uv_async_t handle;
		std::atomic_bool active{true};
	};

	void onNodeWakeupAsync(uv_async_t *handle)
	{
		if (handle == nullptr || handle->data == nullptr) return;
		FNodeWakeupAsync *async = static_cast<FNodeWakeupAsync *>(handle->data);
		if (!async->active.load(std::memory_order_acquire)) return;
		runtime_poll();
	}

	void onNodeWakeupClosed(uv_handle_t *handle)
	{
		if (handle != nullptr && handle->data != nullptr)
		{
			delete static_cast<FNodeWakeupAsync *>(handle->data);
		}
	}

	void RUNTIME_SDK_CALL onRuntimeNodeWakeup(void *userData)
	{
		FNodeWakeupAsync *async = static_cast<FNodeWakeupAsync *>(userData);
		if (async != nullptr && async->active.load(std::memory_order_acquire))
		{
			uv_async_send(&async->handle);
		}
	}

	struct FCallbackRef
	{
		napi_env env = nullptr;
		napi_ref ref = nullptr;

		void reset()
		{
			if (this->env != nullptr && this->ref != nullptr)
			{
				napi_delete_reference(this->env, this->ref);
			}
			this->env = nullptr;
			this->ref = nullptr;
		}

		void set(napi_env targetEnv, napi_value value)
		{
			this->reset();
			if (value == nullptr) return;
			napi_valuetype type = napi_undefined;
			if (napi_typeof(targetEnv, value, &type) == napi_ok && type == napi_function)
			{
				if (napi_create_reference(targetEnv, value, 1, &this->ref) == napi_ok)
				{
					this->env = targetEnv;
				}
			}
		}
	};

	struct FRuntimeNodeState
	{
		napi_env env = nullptr;
		napi_async_context asyncContext = nullptr;
		FCallbackRef onOpen;
		FCallbackRef onClose;
		FCallbackRef onTask;
		FCallbackRef onStream;
		FCallbackRef onEvent;
		FCallbackRef onCancel;
		FCallbackRef onReply;
		uint32_t listenerId = 0U;
		FNodeWakeupAsync *wakeupAsync = nullptr;
		bool disposing = false;

		void closeWakeupAsync()
		{
			if (this->wakeupAsync != nullptr)
			{
				FNodeWakeupAsync *async = this->wakeupAsync;
				this->wakeupAsync = nullptr;
				async->active.store(false, std::memory_order_release);
				uv_close(reinterpret_cast<uv_handle_t *>(&async->handle), &onNodeWakeupClosed);
			}
		}

		void dispose()
		{
			this->disposing = true;
			runtime_destroy();
			this->closeWakeupAsync();
			this->listenerId = 0U;
			this->onOpen.reset();
			this->onClose.reset();
			this->onTask.reset();
			this->onStream.reset();
			this->onEvent.reset();
			this->onCancel.reset();
			this->onReply.reset();
			if (this->env != nullptr && this->asyncContext != nullptr)
			{
				napi_async_destroy(this->env, this->asyncContext);
			}
			this->asyncContext = nullptr;
			this->env = nullptr;
		}
	};

	struct FJsAsyncCallback
	{
		FRuntimeNodeState *state;
		napi_env env;
		napi_ref ref;

		FJsAsyncCallback(FRuntimeNodeState *inState, napi_env inEnv, napi_ref inRef)
			: state(inState), env(inEnv), ref(inRef)
		{
		}
	};

	FRuntimeNodeState *getState(napi_env env)
	{
		void *data = nullptr;
		return napi_get_instance_data(env, &data) == napi_ok ? static_cast<FRuntimeNodeState *>(data) : nullptr;
	}

	napi_value globalVal(napi_env env)
	{
		napi_value v = nullptr;
		napi_get_global(env, &v);
		return v;
	}

	napi_value undefinedVal(napi_env env)
	{
		napi_value v = nullptr;
		napi_get_undefined(env, &v);
		return v;
	}

	napi_value nullVal(napi_env env)
	{
		napi_value v = nullptr;
		napi_get_null(env, &v);
		return v;
	}

	napi_value boolVal(napi_env env, bool value)
	{
		napi_value v = nullptr;
		napi_get_boolean(env, value, &v);
		return v;
	}

	napi_value int32Val(napi_env env, int32_t value)
	{
		napi_value v = nullptr;
		napi_create_int32(env, value, &v);
		return v;
	}

	napi_value uint32Val(napi_env env, uint32_t value)
	{
		napi_value v = nullptr;
		napi_create_uint32(env, value, &v);
		return v;
	}

	napi_value stringVal(napi_env env, const char *str)
	{
		napi_value v = nullptr;
		napi_create_string_utf8(env, str != nullptr ? str : "", NAPI_AUTO_LENGTH, &v);
		return v;
	}

	constexpr double kMaxSafeInteger = 9007199254740991.0;

	napi_value uint64Val(napi_env env, uint64_t value)
	{
		napi_value v = nullptr;
		if (value <= 0xffffffffULL)
		{
			napi_create_uint32(env, static_cast<uint32_t>(value), &v);
		}
		else
		{
			napi_create_double(env, static_cast<double>(value), &v);
		}
		return v;
	}

	bool getUint64(napi_env env, napi_value value, uint64_t &out)
	{
		out = 0ULL;
		if (value == nullptr) return false;
		double d = 0.0;
		if (napi_get_value_double(env, value, &d) != napi_ok ||
			!std::isfinite(d) || d < 0.0 || d > kMaxSafeInteger || std::floor(d) != d)
		{
			return false;
		}
		out = static_cast<uint64_t>(d);
		return true;
	}

	bool getBytes(napi_env env, napi_value value, const uint8_t *&dataOut, uint32_t &lenOut)
	{
		dataOut = nullptr;
		lenOut = 0U;
		if (value == nullptr) return true;
		napi_valuetype vtype = napi_undefined;
		if (napi_typeof(env, value, &vtype) == napi_ok && (vtype == napi_null || vtype == napi_undefined))
		{
			return true;
		}
		bool isTyped = false;
		if (napi_is_typedarray(env, value, &isTyped) != napi_ok || !isTyped)
		{
			return false;
		}
		napi_typedarray_type type = napi_uint8_array;
		napi_value ab = nullptr;
		size_t length = 0U;
		size_t offset = 0U;
		void *data = nullptr;
		if (napi_get_typedarray_info(env, value, &type, &length, &data, &ab, &offset) != napi_ok ||
			(type != napi_uint8_array && type != napi_uint8_clamped_array) ||
			length > 0xffffffffU)
		{
			return false;
		}
		dataOut = length > 0U ? static_cast<const uint8_t *>(data) : nullptr;
		lenOut = static_cast<uint32_t>(length);
		return true;
	}

	/** 提取 Uint8Array 或 UTF-8 字符串为字节数组（null/undefined 视为空） */
	bool extractBytesOrString(napi_env env, napi_value value, std::vector<uint8_t> &out)
	{
		out.clear();
		if (value == nullptr) return true;
		napi_valuetype vtype = napi_undefined;
		if (napi_typeof(env, value, &vtype) != napi_ok) return false;
		if (vtype == napi_null || vtype == napi_undefined) return true;
		if (vtype == napi_string)
		{
			size_t len = 0U;
			if (napi_get_value_string_utf8(env, value, nullptr, 0, &len) != napi_ok) return false;
			if (len > 0U)
			{
				std::string tmp(len, '\0');
				napi_get_value_string_utf8(env, value, &tmp[0], len + 1U, &len);
				out.assign(reinterpret_cast<const uint8_t *>(tmp.data()),
						   reinterpret_cast<const uint8_t *>(tmp.data()) + len);
			}
			return true;
		}
		const uint8_t *ptr = nullptr;
		uint32_t len = 0U;
		if (!getBytes(env, value, ptr, len)) return false;
		if (ptr != nullptr && len > 0U)
		{
			out.assign(ptr, ptr + len);
		}
		return true;
	}

	napi_value bytesToJs(napi_env env, const uint8_t *data, size_t len)
	{
		napi_value ab = nullptr;
		void *target = nullptr;
		napi_create_arraybuffer(env, len, &target, &ab);
		if (data != nullptr && len > 0U && target != nullptr)
		{
			std::memcpy(target, data, len);
		}
		napi_value result = nullptr;
		napi_create_typedarray(env, napi_uint8_array, len, ab, 0, &result);
		return result;
	}

	napi_value envelopeToJs(napi_env env, const envelope_t &envelope)
	{
		napi_value envObj = nullptr;
		napi_create_object(env, &envObj);
		napi_set_named_property(env, envObj, "version", uint32Val(env, envelope.version));
		napi_set_named_property(env, envObj, "type", uint32Val(env, envelope.type));
		napi_set_named_property(env, envObj, "ctrl", uint32Val(env, envelope.ctrl));
		napi_set_named_property(env, envObj, "seq", uint64Val(env, envelope.seq));
		napi_set_named_property(env, envObj, "id", uint64Val(env, envelope.id));
		napi_set_named_property(env, envObj, "flag", uint32Val(env, envelope.flag));
		napi_set_named_property(env, envObj, "payload", bytesToJs(env, envelope.payload, envelope.payloadLen));
		return envObj;
	}

	void dispatchEnvelopeCallback(FRuntimeNodeState *state, FCallbackRef &cbRef, uint32_t clientId, const envelope_t *envelope)
	{
		if (state == nullptr || state->disposing || envelope == nullptr || cbRef.env == nullptr || cbRef.ref == nullptr)
		{
			return;
		}
		napi_env env = cbRef.env;
		napi_handle_scope scope = nullptr;
		if (napi_open_handle_scope(env, &scope) != napi_ok) return;
		napi_value argv[2] = {uint32Val(env, clientId), envelopeToJs(env, *envelope)};
		napi_value fn = nullptr;
		if (napi_get_reference_value(env, cbRef.ref, &fn) == napi_ok && fn != nullptr)
		{
			napi_make_callback(env, state->asyncContext, globalVal(env), fn, 2U, argv, nullptr);
		}
		napi_close_handle_scope(env, scope);
	}

	void RUNTIME_SDK_CALL onNativeTask(void *ud, uint32_t cid, const envelope_t *env)
	{
		if (auto *s = static_cast<FRuntimeNodeState *>(ud)) dispatchEnvelopeCallback(s, s->onTask, cid, env);
	}
	void RUNTIME_SDK_CALL onNativeStream(void *ud, uint32_t cid, const envelope_t *env)
	{
		if (auto *s = static_cast<FRuntimeNodeState *>(ud)) dispatchEnvelopeCallback(s, s->onStream, cid, env);
	}
	void RUNTIME_SDK_CALL onNativeEvent(void *ud, uint32_t cid, const envelope_t *env)
	{
		if (auto *s = static_cast<FRuntimeNodeState *>(ud)) dispatchEnvelopeCallback(s, s->onEvent, cid, env);
	}
	void RUNTIME_SDK_CALL onNativeCancel(void *ud, uint32_t cid, const envelope_t *env)
	{
		if (auto *s = static_cast<FRuntimeNodeState *>(ud)) dispatchEnvelopeCallback(s, s->onCancel, cid, env);
	}
	void RUNTIME_SDK_CALL onNativeReply(void *ud, uint32_t cid, const envelope_t *env)
	{
		if (auto *s = static_cast<FRuntimeNodeState *>(ud)) dispatchEnvelopeCallback(s, s->onReply, cid, env);
	}

	void RUNTIME_SDK_CALL onNativeOpen(void *userData, uint32_t clientId)
	{
		FRuntimeNodeState *state = static_cast<FRuntimeNodeState *>(userData);
		if (state == nullptr || state->disposing || state->onOpen.env == nullptr || state->onOpen.ref == nullptr) return;
		napi_env env = state->onOpen.env;
		napi_handle_scope scope = nullptr;
		if (napi_open_handle_scope(env, &scope) != napi_ok) return;
		napi_value arg = uint32Val(env, clientId);
		napi_value fn = nullptr;
		if (napi_get_reference_value(env, state->onOpen.ref, &fn) == napi_ok && fn != nullptr)
		{
			napi_make_callback(env, state->asyncContext, globalVal(env), fn, 1U, &arg, nullptr);
		}
		napi_close_handle_scope(env, scope);
	}

	void RUNTIME_SDK_CALL onNativeClose(void *userData, uint32_t clientId)
	{
		FRuntimeNodeState *state = static_cast<FRuntimeNodeState *>(userData);
		if (state == nullptr || state->disposing || state->onClose.env == nullptr || state->onClose.ref == nullptr) return;
		napi_env env = state->onClose.env;
		napi_handle_scope scope = nullptr;
		if (napi_open_handle_scope(env, &scope) != napi_ok) return;
		napi_value arg = uint32Val(env, clientId);
		napi_value fn = nullptr;
		if (napi_get_reference_value(env, state->onClose.ref, &fn) == napi_ok && fn != nullptr)
		{
			napi_make_callback(env, state->asyncContext, globalVal(env), fn, 1U, &arg, nullptr);
		}
		napi_close_handle_scope(env, scope);
	}

	void RUNTIME_SDK_CALL onNativeAsyncCallback(void *userData, uint32_t clientId, const envelope_t *envelope)
	{
		FJsAsyncCallback *ctx = static_cast<FJsAsyncCallback *>(userData);
		if (ctx == nullptr) return;
		napi_env env = ctx->env;
		napi_ref ref = ctx->ref;
		FRuntimeNodeState *state = ctx->state;
		delete ctx;
		if (env == nullptr || ref == nullptr) return;
		if (state == nullptr || state->disposing)
		{
			napi_delete_reference(env, ref);
			return;
		}
		napi_handle_scope scope = nullptr;
		if (napi_open_handle_scope(env, &scope) != napi_ok)
		{
			napi_delete_reference(env, ref);
			return;
		}
		napi_value fn = nullptr;
		const napi_status refStatus = napi_get_reference_value(env, ref, &fn);
		napi_delete_reference(env, ref);
		if (refStatus == napi_ok && fn != nullptr)
		{
			napi_value envVal = envelope != nullptr ? envelopeToJs(env, *envelope) : nullVal(env);
			napi_value argv[2] = {uint32Val(env, clientId), envVal};
			napi_make_callback(env, state->asyncContext, globalVal(env), fn, 2U, argv, nullptr);
		}
		napi_close_handle_scope(env, scope);
	}

	void registerNativeCallbacks(FRuntimeNodeState *state)
	{
		if (state == nullptr || state->listenerId != 0U) return;
		runtime_callbacks_t cbs = {};
		cbs.size = static_cast<uint32_t>(sizeof(cbs));
		cbs.userData = state;
		cbs.onOpen = &onNativeOpen;
		cbs.onClose = &onNativeClose;
		cbs.onTask = &onNativeTask;
		cbs.onStream = &onNativeStream;
		cbs.onEvent = &onNativeEvent;
		cbs.onCancel = &onNativeCancel;
		cbs.onReply = &onNativeReply;
		state->listenerId = runtime_on(&cbs);
	}

	napi_value jsAbiVersion(napi_env env, napi_callback_info) { return uint32Val(env, runtime_abi_version()); }
	napi_value jsEnvelopeVersion(napi_env env, napi_callback_info) { return uint32Val(env, runtime_envelope_version()); }
	napi_value jsIsInSyncWait(napi_env env, napi_callback_info) { return boolVal(env, runtime_is_in_sync_wait() == RUNTIME_SDK_TRUE); }
	napi_value jsBoundPort(napi_env env, napi_callback_info) { return int32Val(env, runtime_get_bound_port()); }

	napi_value jsSetHostType(napi_env env, napi_callback_info info)
	{
		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (argc < 1) return boolVal(env, false);
		size_t len = 0U;
		if (napi_get_value_string_utf8(env, argv[0], nullptr, 0, &len) != napi_ok || len == 0U)
		{
			return boolVal(env, false);
		}
		std::string hostType(len, '\0');
		napi_get_value_string_utf8(env, argv[0], &hostType[0], len + 1U, &len);
		return boolVal(env, runtime_set_host_type(hostType.c_str()) == RUNTIME_SDK_TRUE);
	}

	napi_value jsSetDomain(napi_env env, napi_callback_info info)
	{
		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (argc < 1 || argv[0] == nullptr)
		{
			return boolVal(env, runtime_set_domain(nullptr) == RUNTIME_SDK_TRUE);
		}
		napi_valuetype vt = napi_undefined;
		if (napi_typeof(env, argv[0], &vt) == napi_ok && (vt == napi_null || vt == napi_undefined))
		{
			return boolVal(env, runtime_set_domain(nullptr) == RUNTIME_SDK_TRUE);
		}
		size_t len = 0U;
		if (napi_get_value_string_utf8(env, argv[0], nullptr, 0, &len) != napi_ok)
		{
			return boolVal(env, false);
		}
		std::string domain(len, '\0');
		if (len > 0U)
		{
			napi_get_value_string_utf8(env, argv[0], &domain[0], len + 1U, &len);
		}
		return boolVal(env, runtime_set_domain(domain.c_str()) == RUNTIME_SDK_TRUE);
	}

	napi_value jsSetHostData(napi_env env, napi_callback_info info)
	{
		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		std::vector<uint8_t> bytes;
		if (argc >= 1 && !extractBytesOrString(env, argv[0], bytes))
		{
			return boolVal(env, false);
		}
		return boolVal(env, runtime_set_host_data(
								bytes.empty() ? nullptr : bytes.data(),
								static_cast<uint32_t>(bytes.size())) == RUNTIME_SDK_TRUE);
	}

	napi_value jsListHosts(napi_env env, napi_callback_info)
	{
		runtime_host_info_t *items = nullptr;
		uint32_t count = 0U;
		napi_value arr = nullptr;
		napi_create_array(env, &arr);
		if (runtime_list_hosts(&items, &count) != RUNTIME_SDK_TRUE || items == nullptr || count == 0U)
		{
			return arr;
		}
		for (uint32_t i = 0U; i < count; ++i)
		{
			napi_value obj = nullptr;
			napi_create_object(env, &obj);
			napi_set_named_property(env, obj, "hostPort", int32Val(env, items[i].hostPort));
			napi_set_named_property(env, obj, "processId", uint32Val(env, items[i].processId));
			napi_set_named_property(env, obj, "envelopeProtoVersion", uint32Val(env, items[i].envelopeProtoVersion));
			napi_set_named_property(env, obj, "hostType", stringVal(env, items[i].hostType));
			napi_set_named_property(env, obj, "domain", stringVal(env, items[i].domain));
			napi_set_named_property(env, obj, "hostData", bytesToJs(env, items[i].hostData, items[i].hostDataLen));
			napi_set_element(env, arr, i, obj);
		}
		runtime_free(items);
		return arr;
	}

	napi_value jsInit(napi_env env, napi_callback_info info)
	{
		FRuntimeNodeState *state = getState(env);
		if (state == nullptr) return boolVal(env, false);

		std::string hostType;
		std::string domain;
		bool hasDomain = false;
		std::vector<uint8_t> hostData;
		bool hasHostData = false;

		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (argc >= 1 && argv[0] != nullptr)
		{
			napi_valuetype argType = napi_undefined;
			if (napi_typeof(env, argv[0], &argType) == napi_ok && argType == napi_object)
			{
				napi_value hostTypeProp = nullptr;
				if (napi_get_named_property(env, argv[0], "hostType", &hostTypeProp) == napi_ok && hostTypeProp != nullptr)
				{
					napi_valuetype propType = napi_undefined;
					if (napi_typeof(env, hostTypeProp, &propType) == napi_ok && propType == napi_string)
					{
						size_t len = 0U;
						if (napi_get_value_string_utf8(env, hostTypeProp, nullptr, 0, &len) == napi_ok && len > 0U)
						{
							hostType.resize(len, '\0');
							napi_get_value_string_utf8(env, hostTypeProp, &hostType[0], len + 1U, &len);
						}
					}
				}
				napi_value domainProp = nullptr;
				if (napi_get_named_property(env, argv[0], "domain", &domainProp) == napi_ok && domainProp != nullptr)
				{
					napi_valuetype propType = napi_undefined;
					if (napi_typeof(env, domainProp, &propType) == napi_ok && propType == napi_string)
					{
						hasDomain = true;
						size_t len = 0U;
						if (napi_get_value_string_utf8(env, domainProp, nullptr, 0, &len) == napi_ok && len > 0U)
						{
							domain.resize(len, '\0');
							napi_get_value_string_utf8(env, domainProp, &domain[0], len + 1U, &len);
						}
					}
				}
				bool hasProp = false;
				if (napi_has_named_property(env, argv[0], "hostData", &hasProp) == napi_ok && hasProp)
				{
					napi_value dataProp = nullptr;
					if (napi_get_named_property(env, argv[0], "hostData", &dataProp) == napi_ok && dataProp != nullptr)
					{
						napi_valuetype dt = napi_undefined;
						if (napi_typeof(env, dataProp, &dt) == napi_ok && dt != napi_undefined)
						{
							if (!extractBytesOrString(env, dataProp, hostData))
							{
								return boolVal(env, false);
							}
							hasHostData = true;
						}
					}
				}
			}
		}

		if (state->wakeupAsync == nullptr)
		{
			uv_loop_t *loop = nullptr;
			if (napi_get_uv_event_loop(env, &loop) != napi_ok || loop == nullptr)
			{
				loop = uv_default_loop();
			}
			if (loop == nullptr) return boolVal(env, false);
			FNodeWakeupAsync *async = new FNodeWakeupAsync();
			if (uv_async_init(loop, &async->handle, &onNodeWakeupAsync) != 0)
			{
				delete async;
				return boolVal(env, false);
			}
			async->handle.data = async;
			state->wakeupAsync = async;
		}
		registerNativeCallbacks(state);

		runtime_init_options_t options = {};
		options.size = static_cast<uint32_t>(sizeof(options));
		options.dispatchMode = RUNTIME_DISPATCH_EXTERNAL;
		options.hostType = hostType.empty() ? nullptr : hostType.c_str();
		options.onWakeup = &onRuntimeNodeWakeup;
		options.wakeupUserData = state->wakeupAsync;
		options.domain = hasDomain ? domain.c_str() : nullptr;
		if (hasHostData)
		{
			options.hostData = hostData.empty() ? nullptr : hostData.data();
			options.hostDataLen = static_cast<uint32_t>(hostData.size());
		}

		const bool ok = runtime_init_ex(&options) == RUNTIME_SDK_TRUE;
		if (!ok) state->closeWakeupAsync();
		return boolVal(env, ok);
	}

	napi_value jsDestroy(napi_env env, napi_callback_info)
	{
		if (FRuntimeNodeState *state = getState(env))
		{
			runtime_destroy();
			state->closeWakeupAsync();
			state->listenerId = 0U;
		}
		return undefinedVal(env);
	}

	napi_value jsNextTaskId(napi_env env, napi_callback_info) { return uint64Val(env, runtime_next_task_id()); }

	napi_value jsTask(napi_env env, napi_callback_info info)
	{
		size_t argc = 3;
		napi_value argv[3] = {nullptr, nullptr, nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t clientId = 0U;
		uint32_t flag = 0U;
		const uint8_t *payload = nullptr;
		uint32_t payloadLen = 0U;
		if (argc < 2 ||
			napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
			napi_get_value_uint32(env, argv[1], &flag) != napi_ok ||
			!getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
		{
			return uint64Val(env, 0ULL);
		}
		runtime_task_options_t options = {clientId, flag, payloadLen, payload};
		return uint64Val(env, runtime_task(&options));
	}

	napi_value jsTaskAsync(napi_env env, napi_callback_info info)
	{
		size_t argc = 4;
		napi_value argv[4] = {nullptr, nullptr, nullptr, nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t clientId = 0U;
		uint32_t flag = 0U;
		const uint8_t *payload = nullptr;
		uint32_t payloadLen = 0U;
		if (argc < 2 ||
			napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
			napi_get_value_uint32(env, argv[1], &flag) != napi_ok ||
			!getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
		{
			return boolVal(env, false);
		}
		runtime_task_options_t options = {clientId, flag, payloadLen, payload};

		napi_valuetype cbType = napi_undefined;
		if (argc >= 4 && argv[3] != nullptr && napi_typeof(env, argv[3], &cbType) == napi_ok && cbType == napi_function)
		{
			FRuntimeNodeState *state = getState(env);
			if (state == nullptr) return boolVal(env, false);
			napi_ref ref = nullptr;
			if (napi_create_reference(env, argv[3], 1, &ref) != napi_ok) return boolVal(env, false);
			FJsAsyncCallback *ctx = new FJsAsyncCallback{state, env, ref};
			runtime_task_callback_t cb = &onNativeAsyncCallback;
			const runtime_sdk_bool_t ok = runtime_async_task(&options, &cb, ctx);
			if (ok != RUNTIME_SDK_TRUE)
			{
				napi_delete_reference(env, ref);
				delete ctx;
			}
			return boolVal(env, ok == RUNTIME_SDK_TRUE);
		}
		return boolVal(env, runtime_async_task(&options, nullptr, nullptr) == RUNTIME_SDK_TRUE);
	}

	napi_value jsTaskSync(napi_env env, napi_callback_info info)
	{
		size_t argc = 3;
		napi_value argv[3] = {nullptr, nullptr, nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t clientId = 0U;
		uint32_t flag = 0U;
		const uint8_t *payload = nullptr;
		uint32_t payloadLen = 0U;
		if (argc < 2 ||
			napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
			napi_get_value_uint32(env, argv[1], &flag) != napi_ok ||
			!getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
		{
			return nullVal(env);
		}
		runtime_task_options_t options = {clientId, flag, payloadLen, payload};
		envelope_t *reply = nullptr;
		if (runtime_sync_task(&options, &reply) != RUNTIME_SDK_TRUE || reply == nullptr)
		{
			runtime_free(reply);
			return nullVal(env);
		}
		napi_value result = envelopeToJs(env, *reply);
		runtime_free(reply);
		return result;
	}

	napi_value jsStream(napi_env env, napi_callback_info info)
	{
		size_t argc = 5;
		napi_value argv[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t clientId = 0U;
		uint64_t taskId = 0ULL;
		uint32_t streamType = RUNTIME_STREAM_FRAME;
		uint32_t flag = 0U;
		const uint8_t *payload = nullptr;
		uint32_t payloadLen = 0U;
		if (argc < 2 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok || !getUint64(env, argv[1], taskId))
		{
			return uint64Val(env, 0ULL);
		}
		if (argc >= 3 && argv[2] != nullptr) napi_get_value_uint32(env, argv[2], &streamType);
		if (argc >= 4 && argv[3] != nullptr) napi_get_value_uint32(env, argv[3], &flag);
		if (!getBytes(env, argc >= 5 ? argv[4] : nullptr, payload, payloadLen)) return uint64Val(env, 0ULL);

		runtime_stream_options_t options = {};
		options.clientId = clientId;
		options.taskId = taskId;
		options.flag = flag;
		options.type = static_cast<runtime_stream_type_t>(streamType);
		options.payloadLen = payloadLen;
		options.payload = payload;
		return uint64Val(env, runtime_stream(&options));
	}

	napi_value jsStreamAsync(napi_env env, napi_callback_info info)
	{
		size_t argc = 6;
		napi_value argv[6] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t clientId = 0U;
		uint64_t taskId = 0ULL;
		uint32_t streamType = RUNTIME_STREAM_FRAME;
		uint32_t flag = 0U;
		const uint8_t *payload = nullptr;
		uint32_t payloadLen = 0U;
		if (argc < 2 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok || !getUint64(env, argv[1], taskId))
		{
			return boolVal(env, false);
		}
		if (argc >= 3 && argv[2] != nullptr) napi_get_value_uint32(env, argv[2], &streamType);
		if (argc >= 4 && argv[3] != nullptr) napi_get_value_uint32(env, argv[3], &flag);
		if (!getBytes(env, argc >= 5 ? argv[4] : nullptr, payload, payloadLen)) return boolVal(env, false);

		runtime_stream_options_t options = {};
		options.clientId = clientId;
		options.taskId = taskId;
		options.flag = flag;
		options.type = static_cast<runtime_stream_type_t>(streamType);
		options.payloadLen = payloadLen;
		options.payload = payload;

		napi_valuetype cbType = napi_undefined;
		if (argc >= 6 && argv[5] != nullptr && napi_typeof(env, argv[5], &cbType) == napi_ok && cbType == napi_function)
		{
			FRuntimeNodeState *state = getState(env);
			if (state == nullptr) return boolVal(env, false);
			napi_ref ref = nullptr;
			if (napi_create_reference(env, argv[5], 1, &ref) != napi_ok) return boolVal(env, false);
			FJsAsyncCallback *ctx = new FJsAsyncCallback{state, env, ref};
			runtime_stream_callback_t cb = &onNativeAsyncCallback;
			const runtime_sdk_bool_t ok = runtime_async_stream(&options, &cb, ctx);
			if (ok != RUNTIME_SDK_TRUE)
			{
				napi_delete_reference(env, ref);
				delete ctx;
			}
			return boolVal(env, ok == RUNTIME_SDK_TRUE);
		}
		return boolVal(env, runtime_async_stream(&options, nullptr, nullptr) == RUNTIME_SDK_TRUE);
	}

	napi_value jsStreamSync(napi_env env, napi_callback_info info)
	{
		size_t argc = 5;
		napi_value argv[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t clientId = 0U;
		uint64_t taskId = 0ULL;
		uint32_t streamType = RUNTIME_STREAM_FRAME;
		uint32_t flag = 0U;
		const uint8_t *payload = nullptr;
		uint32_t payloadLen = 0U;
		if (argc < 2 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok || !getUint64(env, argv[1], taskId))
		{
			return nullVal(env);
		}
		if (argc >= 3 && argv[2] != nullptr) napi_get_value_uint32(env, argv[2], &streamType);
		if (argc >= 4 && argv[3] != nullptr) napi_get_value_uint32(env, argv[3], &flag);
		if (!getBytes(env, argc >= 5 ? argv[4] : nullptr, payload, payloadLen)) return nullVal(env);

		runtime_stream_options_t options = {};
		options.clientId = clientId;
		options.taskId = taskId;
		options.flag = flag;
		options.type = static_cast<runtime_stream_type_t>(streamType);
		options.payloadLen = payloadLen;
		options.payload = payload;

		envelope_t *reply = nullptr;
		if (runtime_sync_stream(&options, &reply) != RUNTIME_SDK_TRUE || reply == nullptr)
		{
			runtime_free(reply);
			return nullVal(env);
		}
		napi_value result = envelopeToJs(env, *reply);
		runtime_free(reply);
		return result;
	}

	napi_value jsReply(napi_env env, napi_callback_info info)
	{
		size_t argc = 4;
		napi_value argv[4] = {nullptr, nullptr, nullptr, nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t clientId = 0U;
		uint64_t taskId = 0ULL;
		uint64_t seq = 0ULL;
		const uint8_t *payload = nullptr;
		uint32_t payloadLen = 0U;
		if (argc < 2 ||
			napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
			!getUint64(env, argv[1], taskId) ||
			!getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
		{
			return boolVal(env, false);
		}
		if (argc >= 4 && argv[3] != nullptr) getUint64(env, argv[3], seq);
		runtime_reply_options_t options = {clientId, taskId, seq, payloadLen, payload};
		return boolVal(env, runtime_reply(&options) == RUNTIME_SDK_TRUE);
	}

	napi_value jsCancel(napi_env env, napi_callback_info info)
	{
		size_t argc = 3;
		napi_value argv[3] = {nullptr, nullptr, nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t clientId = 0U;
		uint64_t taskId = 0ULL;
		const uint8_t *payload = nullptr;
		uint32_t payloadLen = 0U;
		if (argc < 2 ||
			napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
			!getUint64(env, argv[1], taskId) ||
			!getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
		{
			return boolVal(env, false);
		}
		runtime_cancel_options_t options = {clientId, taskId, payloadLen, payload};
		return boolVal(env, runtime_cancel(&options) == RUNTIME_SDK_TRUE);
	}

	napi_value jsEventCount(napi_env env, napi_callback_info info)
	{
		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t flag = 0U;
		if (argc >= 1 && argv[0] != nullptr) napi_get_value_uint32(env, argv[0], &flag);
		return uint32Val(env, runtime_event_count(flag));
	}

	napi_value jsEventEnvelopes(napi_env env, napi_callback_info info)
	{
		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t flag = 0U;
		if (argc >= 1 && argv[0] != nullptr) napi_get_value_uint32(env, argv[0], &flag);

		runtime_event_item_t *items = nullptr;
		uint32_t count = 0U;
		napi_value arr = nullptr;
		napi_create_array(env, &arr);
		if (runtime_event_envelopes(flag, &items, &count) != RUNTIME_SDK_TRUE || items == nullptr || count == 0U)
		{
			return arr;
		}
		for (uint32_t i = 0U; i < count; ++i)
		{
			napi_value itemObj = nullptr;
			napi_create_object(env, &itemObj);
			napi_set_named_property(env, itemObj, "clientId", uint32Val(env, items[i].clientId));
			napi_set_named_property(env, itemObj, "envelope", envelopeToJs(env, items[i].envelope));
			napi_set_element(env, arr, i, itemObj);
		}
		runtime_free(items);
		return arr;
	}

	napi_value jsEvent(napi_env env, napi_callback_info info)
	{
		size_t argc = 3;
		napi_value argv[3] = {nullptr, nullptr, nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t clientId = 0U;
		uint64_t eventId = 0ULL;
		const uint8_t *payload = nullptr;
		uint32_t payloadLen = 0U;
		if (argc < 2 ||
			napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
			!getUint64(env, argv[1], eventId) ||
			!getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
		{
			return boolVal(env, false);
		}
		runtime_event_options_t options = {clientId, eventId, payloadLen, payload};
		return boolVal(env, runtime_event(&options) == RUNTIME_SDK_TRUE);
	}

	napi_value jsEventAsync(napi_env env, napi_callback_info info)
	{
		size_t argc = 4;
		napi_value argv[4] = {nullptr, nullptr, nullptr, nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t clientId = 0U;
		uint64_t eventId = 0ULL;
		const uint8_t *payload = nullptr;
		uint32_t payloadLen = 0U;
		if (argc < 2 ||
			napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
			!getUint64(env, argv[1], eventId) ||
			!getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
		{
			return boolVal(env, false);
		}
		runtime_event_options_t options = {clientId, eventId, payloadLen, payload};

		napi_valuetype cbType = napi_undefined;
		if (argc >= 4 && argv[3] != nullptr && napi_typeof(env, argv[3], &cbType) == napi_ok && cbType == napi_function)
		{
			FRuntimeNodeState *state = getState(env);
			if (state == nullptr) return boolVal(env, false);
			napi_ref ref = nullptr;
			if (napi_create_reference(env, argv[3], 1, &ref) != napi_ok) return boolVal(env, false);
			FJsAsyncCallback *ctx = new FJsAsyncCallback{state, env, ref};
			runtime_event_callback_t cb = &onNativeAsyncCallback;
			const runtime_sdk_bool_t ok = runtime_async_event(&options, &cb, ctx);
			if (ok != RUNTIME_SDK_TRUE)
			{
				napi_delete_reference(env, ref);
				delete ctx;
			}
			return boolVal(env, ok == RUNTIME_SDK_TRUE);
		}
		return boolVal(env, runtime_async_event(&options, nullptr, nullptr) == RUNTIME_SDK_TRUE);
	}

	napi_value jsEventSync(napi_env env, napi_callback_info info)
	{
		size_t argc = 3;
		napi_value argv[3] = {nullptr, nullptr, nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		uint32_t clientId = 0U;
		uint64_t eventId = 0ULL;
		const uint8_t *payload = nullptr;
		uint32_t payloadLen = 0U;
		if (argc < 2 ||
			napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
			!getUint64(env, argv[1], eventId) ||
			!getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
		{
			return nullVal(env);
		}
		runtime_event_options_t options = {clientId, eventId, payloadLen, payload};
		envelope_t *reply = nullptr;
		if (runtime_sync_event(&options, &reply) != RUNTIME_SDK_TRUE || reply == nullptr)
		{
			runtime_free(reply);
			return nullVal(env);
		}
		napi_value out = envelopeToJs(env, *reply);
		runtime_free(reply);
		return out;
	}

	napi_value jsOnOpen(napi_env env, napi_callback_info info)
	{
		size_t argc = 1; napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env)) s->onOpen.set(env, argc > 0 ? argv[0] : nullptr);
		return undefinedVal(env);
	}
	napi_value jsOnClose(napi_env env, napi_callback_info info)
	{
		size_t argc = 1; napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env)) s->onClose.set(env, argc > 0 ? argv[0] : nullptr);
		return undefinedVal(env);
	}
	napi_value jsOnTask(napi_env env, napi_callback_info info)
	{
		size_t argc = 1; napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env)) s->onTask.set(env, argc > 0 ? argv[0] : nullptr);
		return undefinedVal(env);
	}
	napi_value jsOnStream(napi_env env, napi_callback_info info)
	{
		size_t argc = 1; napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env)) s->onStream.set(env, argc > 0 ? argv[0] : nullptr);
		return undefinedVal(env);
	}
	napi_value jsOnEvent(napi_env env, napi_callback_info info)
	{
		size_t argc = 1; napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env)) s->onEvent.set(env, argc > 0 ? argv[0] : nullptr);
		return undefinedVal(env);
	}
	napi_value jsOnCancel(napi_env env, napi_callback_info info)
	{
		size_t argc = 1; napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env)) s->onCancel.set(env, argc > 0 ? argv[0] : nullptr);
		return undefinedVal(env);
	}
	napi_value jsOnReply(napi_env env, napi_callback_info info)
	{
		size_t argc = 1; napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env)) s->onReply.set(env, argc > 0 ? argv[0] : nullptr);
		return undefinedVal(env);
	}

	void cleanupState(napi_env, void *data, void *)
	{
		FRuntimeNodeState *state = static_cast<FRuntimeNodeState *>(data);
		if (state != nullptr)
		{
			state->dispose();
			delete state;
		}
	}

	napi_value initAddon(napi_env env, napi_value exports)
	{
		FRuntimeNodeState *state = new FRuntimeNodeState();
		state->env = env;
		napi_value resourceName = nullptr;
		napi_create_string_utf8(env, "rapidlink.host", NAPI_AUTO_LENGTH, &resourceName);
		napi_async_init(env, nullptr, resourceName, &state->asyncContext);
		napi_set_instance_data(env, state, cleanupState, nullptr);

		napi_value runtimeObj = nullptr;
		napi_create_object(env, &runtimeObj);
		napi_property_descriptor descriptors[] = {
			{"abiVersion", nullptr, jsAbiVersion, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"envelopeVersion", nullptr, jsEnvelopeVersion, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"isInSyncWait", nullptr, jsIsInSyncWait, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"boundPort", nullptr, jsBoundPort, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"setHostType", nullptr, jsSetHostType, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"setDomain", nullptr, jsSetDomain, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"setHostData", nullptr, jsSetHostData, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"listHosts", nullptr, jsListHosts, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"init", nullptr, jsInit, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"destroy", nullptr, jsDestroy, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"nextTaskId", nullptr, jsNextTaskId, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"task", nullptr, jsTask, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"taskAsync", nullptr, jsTaskAsync, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"taskSync", nullptr, jsTaskSync, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"stream", nullptr, jsStream, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"streamAsync", nullptr, jsStreamAsync, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"streamSync", nullptr, jsStreamSync, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"reply", nullptr, jsReply, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"cancel", nullptr, jsCancel, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"eventCount", nullptr, jsEventCount, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"eventEnvelopes", nullptr, jsEventEnvelopes, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"event", nullptr, jsEvent, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"eventAsync", nullptr, jsEventAsync, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"eventSync", nullptr, jsEventSync, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"onOpen", nullptr, jsOnOpen, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"onClose", nullptr, jsOnClose, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"onTask", nullptr, jsOnTask, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"onStream", nullptr, jsOnStream, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"onEvent", nullptr, jsOnEvent, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"onCancel", nullptr, jsOnCancel, nullptr, nullptr, nullptr, napi_default, nullptr},
			{"onReply", nullptr, jsOnReply, nullptr, nullptr, nullptr, napi_default, nullptr},
		};
		napi_define_properties(env, runtimeObj, sizeof(descriptors) / sizeof(descriptors[0]), descriptors);
		napi_set_named_property(env, exports, "runtime", runtimeObj);
		return exports;
	}
}

NAPI_MODULE(runtime_node, initAddon)
