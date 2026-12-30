/** 负责宿主线程唤醒、监听器和回调的注册、派发及释放。 */
#include "node-callbacks.h"
#include "node-conversion.h"
#include <uv.h>
#include <atomic>

namespace host_node
{
	struct FNodeWakeupAsync
	{
		uv_async_t handle;
		std::atomic_bool active{true};
	};

	void onNodeWakeupAsync(uv_async_t *handle)
	{
		if (handle == nullptr || handle->data == nullptr)
		{
			return;
		}
		FNodeWakeupAsync *async = static_cast<FNodeWakeupAsync *>(handle->data);
		if (!async->active.load(std::memory_order_acquire))
		{
			return;
		}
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

	void FCallbackRef::reset()
	{
		if (this->env != nullptr && this->ref != nullptr)
		{
			napi_delete_reference(this->env, this->ref);
		}
		this->env = nullptr;
		this->ref = nullptr;
	}

	void FCallbackRef::set(napi_env targetEnv, napi_value value)
	{
		this->reset();
		if (value == nullptr)
		{
			return;
		}
		napi_valuetype type = napi_undefined;
		if (napi_typeof(targetEnv, value, &type) == napi_ok && type == napi_function)
		{
			if (napi_create_reference(targetEnv, value, 1, &this->ref) == napi_ok)
			{
				this->env = targetEnv;
			}
		}
	}

	void FRuntimeNodeState::closeWakeupAsync()
	{
		if (this->wakeupAsync != nullptr)
		{
			FNodeWakeupAsync *async = this->wakeupAsync;
			this->wakeupAsync = nullptr;
			async->active.store(false, std::memory_order_release);
			uv_close(reinterpret_cast<uv_handle_t *>(&async->handle), &onNodeWakeupClosed);
		}
	}

	void FRuntimeNodeState::dispose()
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

	FRuntimeNodeState *getState(napi_env env)
	{
		void *data = nullptr;
		return napi_get_instance_data(env, &data) == napi_ok ? static_cast<FRuntimeNodeState *>(data) : nullptr;
	}

	void clearPendingException(napi_env env)
	{
		bool pending = false;
		if (napi_is_exception_pending(env, &pending) == napi_ok && pending)
		{
			napi_value ignored = nullptr;
			napi_get_and_clear_last_exception(env, &ignored);
		}
	}

	void dispatchEnvelopeCallback(FRuntimeNodeState *state, FCallbackRef &cbRef, uint32_t clientId, const envelope_t *envelope)
	{
		if (state == nullptr || state->disposing || envelope == nullptr || cbRef.env == nullptr || cbRef.ref == nullptr)
		{
			return;
		}
		napi_env env = cbRef.env;
		napi_handle_scope scope = nullptr;
		if (napi_open_handle_scope(env, &scope) != napi_ok)
		{
			return;
		}
		napi_value argv[2] = {uint32Val(env, clientId), envelopeToJs(env, *envelope)};
		napi_value fn = nullptr;
		if (napi_get_reference_value(env, cbRef.ref, &fn) == napi_ok && fn != nullptr)
		{
			napi_make_callback(env, state->asyncContext, globalVal(env), fn, 2U, argv, nullptr);
			clearPendingException(env);
		}
		napi_close_handle_scope(env, scope);
	}

	void RUNTIME_SDK_CALL onNativeTask(void *ud, uint32_t cid, const envelope_t *env)
	{
		if (auto *s = static_cast<FRuntimeNodeState *>(ud))
		{
			dispatchEnvelopeCallback(s, s->onTask, cid, env);
		}
	}
	void RUNTIME_SDK_CALL onNativeStream(void *ud, uint32_t cid, const envelope_t *env)
	{
		if (auto *s = static_cast<FRuntimeNodeState *>(ud))
		{
			dispatchEnvelopeCallback(s, s->onStream, cid, env);
		}
	}
	void RUNTIME_SDK_CALL onNativeEvent(void *ud, uint32_t cid, const envelope_t *env)
	{
		if (auto *s = static_cast<FRuntimeNodeState *>(ud))
		{
			dispatchEnvelopeCallback(s, s->onEvent, cid, env);
		}
	}
	void RUNTIME_SDK_CALL onNativeCancel(void *ud, uint32_t cid, const envelope_t *env)
	{
		if (auto *s = static_cast<FRuntimeNodeState *>(ud))
		{
			dispatchEnvelopeCallback(s, s->onCancel, cid, env);
		}
	}
	void RUNTIME_SDK_CALL onNativeReply(void *ud, uint32_t cid, const envelope_t *env)
	{
		if (auto *s = static_cast<FRuntimeNodeState *>(ud))
		{
			dispatchEnvelopeCallback(s, s->onReply, cid, env);
		}
	}

	void RUNTIME_SDK_CALL onNativeOpen(void *userData, uint32_t clientId)
	{
		FRuntimeNodeState *state = static_cast<FRuntimeNodeState *>(userData);
		if (state == nullptr || state->disposing || state->onOpen.env == nullptr || state->onOpen.ref == nullptr)
		{
			return;
		}
		napi_env env = state->onOpen.env;
		napi_handle_scope scope = nullptr;
		if (napi_open_handle_scope(env, &scope) != napi_ok)
		{
			return;
		}
		napi_value arg = uint32Val(env, clientId);
		napi_value fn = nullptr;
		if (napi_get_reference_value(env, state->onOpen.ref, &fn) == napi_ok && fn != nullptr)
		{
			napi_make_callback(env, state->asyncContext, globalVal(env), fn, 1U, &arg, nullptr);
			clearPendingException(env);
		}
		napi_close_handle_scope(env, scope);
	}

	void RUNTIME_SDK_CALL onNativeClose(void *userData, uint32_t clientId)
	{
		FRuntimeNodeState *state = static_cast<FRuntimeNodeState *>(userData);
		if (state == nullptr || state->disposing || state->onClose.env == nullptr || state->onClose.ref == nullptr)
		{
			return;
		}
		napi_env env = state->onClose.env;
		napi_handle_scope scope = nullptr;
		if (napi_open_handle_scope(env, &scope) != napi_ok)
		{
			return;
		}
		napi_value arg = uint32Val(env, clientId);
		napi_value fn = nullptr;
		if (napi_get_reference_value(env, state->onClose.ref, &fn) == napi_ok && fn != nullptr)
		{
			napi_make_callback(env, state->asyncContext, globalVal(env), fn, 1U, &arg, nullptr);
			clearPendingException(env);
		}
		napi_close_handle_scope(env, scope);
	}

	void RUNTIME_SDK_CALL onNativeAsyncCallback(void *userData, uint32_t clientId, const envelope_t *envelope)
	{
		FJsAsyncCallback *ctx = static_cast<FJsAsyncCallback *>(userData);
		if (ctx == nullptr)
		{
			return;
		}
		napi_env env = ctx->env;
		napi_ref ref = ctx->ref;
		FRuntimeNodeState *state = ctx->state;
		delete ctx;
		if (env == nullptr || ref == nullptr)
		{
			return;
		}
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
			clearPendingException(env);
		}
		napi_close_handle_scope(env, scope);
	}

	void registerNativeCallbacks(FRuntimeNodeState *state)
	{
		if (state == nullptr || state->listenerId != 0U)
		{
			return;
		}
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

	bool FRuntimeNodeState::start(const runtime_init_options_t &options)
	{
		if (this->wakeupAsync == nullptr)
		{
			uv_loop_t *loop = nullptr;
			if (napi_get_uv_event_loop(env, &loop) != napi_ok || loop == nullptr)
			{
				loop = uv_default_loop();
			}
			if (loop == nullptr)
			{
				return false;
			}
			FNodeWakeupAsync *async = new FNodeWakeupAsync();
			if (uv_async_init(loop, &async->handle, &onNodeWakeupAsync) != 0)
			{
				delete async;
				return false;
			}
			async->handle.data = async;
			this->wakeupAsync = async;
		}
		registerNativeCallbacks(this);

		const bool ok = runtime_init_external(&options, &onRuntimeNodeWakeup, this->wakeupAsync) == RUNTIME_SDK_TRUE;
		if (!ok)
		{
			this->closeWakeupAsync();
		}
		return ok;
	}

	napi_value jsOnOpen(napi_env env, napi_callback_info info)
	{
		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env))
		{
			s->onOpen.set(env, argc > 0 ? argv[0] : nullptr);
		}
		return undefinedVal(env);
	}
	napi_value jsOnClose(napi_env env, napi_callback_info info)
	{
		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env))
		{
			s->onClose.set(env, argc > 0 ? argv[0] : nullptr);
		}
		return undefinedVal(env);
	}
	napi_value jsOnTask(napi_env env, napi_callback_info info)
	{
		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env))
		{
			s->onTask.set(env, argc > 0 ? argv[0] : nullptr);
		}
		return undefinedVal(env);
	}
	napi_value jsOnStream(napi_env env, napi_callback_info info)
	{
		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env))
		{
			s->onStream.set(env, argc > 0 ? argv[0] : nullptr);
		}
		return undefinedVal(env);
	}
	napi_value jsOnEvent(napi_env env, napi_callback_info info)
	{
		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env))
		{
			s->onEvent.set(env, argc > 0 ? argv[0] : nullptr);
		}
		return undefinedVal(env);
	}
	napi_value jsOnCancel(napi_env env, napi_callback_info info)
	{
		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env))
		{
			s->onCancel.set(env, argc > 0 ? argv[0] : nullptr);
		}
		return undefinedVal(env);
	}
	napi_value jsOnReply(napi_env env, napi_callback_info info)
	{
		size_t argc = 1;
		napi_value argv[1] = {nullptr};
		napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
		if (auto *s = getState(env))
		{
			s->onReply.set(env, argc > 0 ? argv[0] : nullptr);
		}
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
} // namespace host_node
