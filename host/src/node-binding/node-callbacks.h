#ifndef RAPIDLINK_HOST_NODE_CALLBACKS_H
#define RAPIDLINK_HOST_NODE_CALLBACKS_H

#include "runtime-sdk.h"
#include <node_api.h>
#include <cstdint>

namespace host_node
{
    struct FNodeWakeupAsync;

    struct FCallbackRef
    {
        napi_env env = nullptr;
        napi_ref ref = nullptr;

        void reset();
        void set(napi_env targetEnv, napi_value value);
    };

    /** 当前 Node 环境持有的监听器、回调引用与 libuv 唤醒句柄。 */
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

        bool start(const runtime_init_options_t &options);
        void closeWakeupAsync();
        void dispose();
    };

    /** 单次异步请求的回调上下文，由完成回调或发起失败路径释放。 */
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

    FRuntimeNodeState *getState(napi_env env);
    void cleanupState(napi_env env, void *data, void *hint);
    void RUNTIME_SDK_CALL onNativeAsyncCallback(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

    napi_value jsOnOpen(napi_env env, napi_callback_info info);
    napi_value jsOnClose(napi_env env, napi_callback_info info);
    napi_value jsOnTask(napi_env env, napi_callback_info info);
    napi_value jsOnStream(napi_env env, napi_callback_info info);
    napi_value jsOnEvent(napi_env env, napi_callback_info info);
    napi_value jsOnCancel(napi_env env, napi_callback_info info);
    napi_value jsOnReply(napi_env env, napi_callback_info info);
} // namespace host_node

#endif
