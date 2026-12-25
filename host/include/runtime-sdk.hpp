/**
 * RapidLink Host C++ 面向对象薄封装：
 * - 静态/直接链接模式：直接包含 "runtime-sdk.hpp"（自动引入 "runtime-sdk.h"）；
 * - 动态加载模式（VS2010 / VS2012 等）：先包含 "runtime-sdk-cpp.h" 再包含 "runtime-sdk.hpp"。
 */
#ifndef RAPIDLINK_RUNTIME_SDK_HPP
#define RAPIDLINK_RUNTIME_SDK_HPP

#if !defined(RAPIDLINK_RUNTIME_SDK_H) && !defined(RAPIDLINK_RUNTIME_SDK_CPP_H)
#include "runtime-sdk.h"
#endif

#include <stddef.h>

#if defined(__cplusplus) && (__cplusplus >= 201103L || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L))
#define RAPIDLINK_RUNTIME_SDK_HAS_CXX11 1
#pragma pack(push)
#pragma pack()
#include <functional>
#include <new>
#include <utility>
#pragma pack(pop)
#else
#define RAPIDLINK_RUNTIME_SDK_HAS_CXX11 0
#endif

namespace runtime
{
#if RAPIDLINK_RUNTIME_SDK_HAS_CXX11
    struct RuntimeCallbacks
    {
        std::function<void(uint32_t clientId)> onOpen;
        std::function<void(uint32_t clientId)> onClose;
        std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> onTask;
        std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> onStream;
        std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> onEvent;
        std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> onCancel;
        std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> onReply;
    };

    typedef RuntimeCallbacks Callbacks;

    namespace detail
    {
        typedef std::function<void(uint32_t)> ClientHandler;
        typedef std::function<void(uint32_t, const runtime_envelope_t *)> EnvelopeHandler;

        template <typename T>
        inline void RUNTIME_SDK_CALL deleteHolder(void *userData)
        {
            delete static_cast<T *>(userData);
        }

        inline void RUNTIME_SDK_CALL invokeOnceEnvelope(void *userData, uint32_t clientId, const runtime_envelope_t *envelope)
        {
            EnvelopeHandler *holder = static_cast<EnvelopeHandler *>(userData);
            if (holder == NULL) return;
            EnvelopeHandler fn = std::move(*holder);
            delete holder;
            if (fn) fn(clientId, envelope);
        }

        inline void RUNTIME_SDK_CALL invokeClient(void *userData, uint32_t clientId)
        {
            ClientHandler *fn = static_cast<ClientHandler *>(userData);
            if (fn != NULL && *fn) (*fn)(clientId);
        }

        inline void RUNTIME_SDK_CALL invokeEnvelope(void *userData, uint32_t clientId, const runtime_envelope_t *envelope)
        {
            EnvelopeHandler *fn = static_cast<EnvelopeHandler *>(userData);
            if (fn != NULL && *fn) (*fn)(clientId, envelope);
        }

        template <ClientHandler RuntimeCallbacks::*Member>
        inline void RUNTIME_SDK_CALL invokeBatchClient(void *userData, uint32_t clientId)
        {
            RuntimeCallbacks *cbs = static_cast<RuntimeCallbacks *>(userData);
            if (cbs != NULL && (cbs->*Member)) (cbs->*Member)(clientId);
        }

        template <EnvelopeHandler RuntimeCallbacks::*Member>
        inline void RUNTIME_SDK_CALL invokeBatchEnvelope(void *userData, uint32_t clientId, const runtime_envelope_t *envelope)
        {
            RuntimeCallbacks *cbs = static_cast<RuntimeCallbacks *>(userData);
            if (cbs != NULL && (cbs->*Member)) (cbs->*Member)(clientId, envelope);
        }

        template <typename TOptions, typename TNativeFn>
        inline bool sendAsyncWithLambda(const TOptions &options, EnvelopeHandler callback, TNativeFn nativeFn)
        {
            if (!callback)
            {
                return nativeFn(&options, NULL, NULL) == RUNTIME_SDK_TRUE;
            }
            EnvelopeHandler *holder = new (std::nothrow) EnvelopeHandler(std::move(callback));
            if (holder == NULL) return false;
            void(RUNTIME_SDK_CALL * cb)(void *, uint32_t, const runtime_envelope_t *) = &invokeOnceEnvelope;
            const runtime_sdk_bool_t ok = nativeFn(&options, &cb, holder);
            if (ok != RUNTIME_SDK_TRUE) delete holder;
            return ok == RUNTIME_SDK_TRUE;
        }

        inline uint32_t registerClientListener(ClientHandler listener, void (RUNTIME_SDK_CALL *runtime_callbacks_t::*slot)(void *, uint32_t))
        {
            if (!listener) return 0U;
            ClientHandler *holder = new (std::nothrow) ClientHandler(std::move(listener));
            if (holder == NULL) return 0U;
            runtime_callbacks_t native = {};
            native.size = static_cast<uint32_t>(sizeof(native));
            native.userData = holder;
            native.*slot = &invokeClient;
            native.onDispose = &deleteHolder<ClientHandler>;
            const uint32_t id = ::runtime_on(&native);
            if (id == 0U) delete holder;
            return id;
        }

        inline uint32_t registerEnvelopeListener(EnvelopeHandler listener, void (RUNTIME_SDK_CALL *runtime_callbacks_t::*slot)(void *, uint32_t, const runtime_envelope_t *))
        {
            if (!listener) return 0U;
            EnvelopeHandler *holder = new (std::nothrow) EnvelopeHandler(std::move(listener));
            if (holder == NULL) return 0U;
            runtime_callbacks_t native = {};
            native.size = static_cast<uint32_t>(sizeof(native));
            native.userData = holder;
            native.*slot = &invokeEnvelope;
            native.onDispose = &deleteHolder<EnvelopeHandler>;
            const uint32_t id = ::runtime_on(&native);
            if (id == 0U) delete holder;
            return id;
        }
    }
#endif

    class RuntimeHost
    {
    public:
        RuntimeHost() {}

        uint32_t abiVersion() const { return ::runtime_abi_version(); }
        uint32_t envelopeVersion() const { return ::runtime_envelope_version(); }

        bool setHostType(const char *hostType) const
        {
            return ::runtime_set_host_type(hostType) == RUNTIME_SDK_TRUE;
        }

        bool setDomain(const char *domain) const
        {
            return ::runtime_set_domain(domain) == RUNTIME_SDK_TRUE;
        }

        bool setHostData(const uint8_t *data, uint32_t dataLen) const
        {
            return ::runtime_set_host_data(data, dataLen) == RUNTIME_SDK_TRUE;
        }

        int32_t boundPort() const
        {
            return ::runtime_get_bound_port();
        }

        bool listHosts(runtime_host_info_t **outHosts, uint32_t *outCount) const
        {
            return ::runtime_list_hosts(outHosts, outCount) == RUNTIME_SDK_TRUE;
        }

        bool init() const { return ::runtime_init() == RUNTIME_SDK_TRUE; }
        bool init(const runtime_init_options_t &options) const
        {
            return ::runtime_init_ex(&options) == RUNTIME_SDK_TRUE;
        }

        void destroy() const { ::runtime_destroy(); }
        bool poll() const { return ::runtime_poll() == RUNTIME_SDK_TRUE; }
        bool run() const { return ::runtime_run() == RUNTIME_SDK_TRUE; }
        void stop() const { ::runtime_stop(); }
        bool isInSyncWait() const { return ::runtime_is_in_sync_wait() == RUNTIME_SDK_TRUE; }
        uint64_t nextTaskId() const { return ::runtime_next_task_id(); }
        void free(const void *ptr) const { ::runtime_free(ptr); }

        uint64_t task(const runtime_task_options_t &options) const { return ::runtime_task(&options); }

        bool taskAsync(const runtime_task_options_t &options, runtime_task_callback_t callback = NULL, void *userData = NULL) const
        {
            return ::runtime_async_task(&options, callback != NULL ? &callback : NULL, userData) == RUNTIME_SDK_TRUE;
        }

#if RAPIDLINK_RUNTIME_SDK_HAS_CXX11
        bool taskAsync(const runtime_task_options_t &options, std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> callback) const
        {
            return detail::sendAsyncWithLambda(options, std::move(callback), &::runtime_async_task);
        }
#endif

        runtime_envelope_t *taskSync(const runtime_task_options_t &options) const
        {
            runtime_envelope_t *reply = NULL;
            return ::runtime_sync_task(&options, &reply) == RUNTIME_SDK_TRUE ? reply : NULL;
        }

        bool taskSync(const runtime_task_options_t &options, runtime_envelope_t **outReply) const
        {
            return ::runtime_sync_task(&options, outReply) == RUNTIME_SDK_TRUE;
        }

        uint64_t stream(const runtime_stream_options_t &options) const { return ::runtime_stream(&options); }

        bool streamAsync(const runtime_stream_options_t &options, runtime_stream_callback_t callback = NULL, void *userData = NULL) const
        {
            return ::runtime_async_stream(&options, callback != NULL ? &callback : NULL, userData) == RUNTIME_SDK_TRUE;
        }

#if RAPIDLINK_RUNTIME_SDK_HAS_CXX11
        bool streamAsync(const runtime_stream_options_t &options, std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> callback) const
        {
            return detail::sendAsyncWithLambda(options, std::move(callback), &::runtime_async_stream);
        }
#endif

        runtime_envelope_t *streamSync(const runtime_stream_options_t &options) const
        {
            runtime_envelope_t *reply = NULL;
            return ::runtime_sync_stream(&options, &reply) == RUNTIME_SDK_TRUE ? reply : NULL;
        }

        bool streamSync(const runtime_stream_options_t &options, runtime_envelope_t **outReply) const
        {
            return ::runtime_sync_stream(&options, outReply) == RUNTIME_SDK_TRUE;
        }

        bool event(const runtime_event_options_t &options) const { return ::runtime_event(&options) == RUNTIME_SDK_TRUE; }

        bool eventAsync(const runtime_event_options_t &options, runtime_event_callback_t callback = NULL, void *userData = NULL) const
        {
            return ::runtime_async_event(&options, callback != NULL ? &callback : NULL, userData) == RUNTIME_SDK_TRUE;
        }

#if RAPIDLINK_RUNTIME_SDK_HAS_CXX11
        bool eventAsync(const runtime_event_options_t &options, std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> callback) const
        {
            return detail::sendAsyncWithLambda(options, std::move(callback), &::runtime_async_event);
        }
#endif

        runtime_envelope_t *eventSync(const runtime_event_options_t &options) const
        {
            runtime_envelope_t *reply = NULL;
            return ::runtime_sync_event(&options, &reply) == RUNTIME_SDK_TRUE ? reply : NULL;
        }

        bool eventSync(const runtime_event_options_t &options, runtime_envelope_t **outReply) const
        {
            return ::runtime_sync_event(&options, outReply) == RUNTIME_SDK_TRUE;
        }

        uint32_t eventCount(uint32_t flag = 0U) const { return ::runtime_event_count(flag); }

        bool eventEnvelopes(uint32_t flag, runtime_event_item_t **outItems, uint32_t *outCount) const
        {
            return ::runtime_event_envelopes(flag, outItems, outCount) == RUNTIME_SDK_TRUE;
        }

        bool reply(const runtime_reply_options_t &options) const { return ::runtime_reply(&options) == RUNTIME_SDK_TRUE; }
        bool cancel(const runtime_cancel_options_t &options) const { return ::runtime_cancel(&options) == RUNTIME_SDK_TRUE; }

        uint32_t on(const runtime_callbacks_t &callbacks) const { return ::runtime_on(&callbacks); }
        bool off(uint32_t listenerId) const { return ::runtime_off(listenerId) == RUNTIME_SDK_TRUE; }

#if RAPIDLINK_RUNTIME_SDK_HAS_CXX11
        uint32_t on(RuntimeCallbacks callbacks) const
        {
            if (!callbacks.onOpen && !callbacks.onClose && !callbacks.onTask && !callbacks.onStream &&
                !callbacks.onEvent && !callbacks.onCancel && !callbacks.onReply)
            {
                return 0U;
            }
            RuntimeCallbacks *holder = new (std::nothrow) RuntimeCallbacks(std::move(callbacks));
            if (holder == NULL) return 0U;
            runtime_callbacks_t native = {};
            native.size = static_cast<uint32_t>(sizeof(native));
            native.userData = holder;
            if (holder->onOpen) native.onOpen = &detail::invokeBatchClient<&RuntimeCallbacks::onOpen>;
            if (holder->onClose) native.onClose = &detail::invokeBatchClient<&RuntimeCallbacks::onClose>;
            if (holder->onTask) native.onTask = &detail::invokeBatchEnvelope<&RuntimeCallbacks::onTask>;
            if (holder->onStream) native.onStream = &detail::invokeBatchEnvelope<&RuntimeCallbacks::onStream>;
            if (holder->onEvent) native.onEvent = &detail::invokeBatchEnvelope<&RuntimeCallbacks::onEvent>;
            if (holder->onCancel) native.onCancel = &detail::invokeBatchEnvelope<&RuntimeCallbacks::onCancel>;
            if (holder->onReply) native.onReply = &detail::invokeBatchEnvelope<&RuntimeCallbacks::onReply>;
            native.onDispose = &detail::deleteHolder<RuntimeCallbacks>;
            const uint32_t id = ::runtime_on(&native);
            if (id == 0U) delete holder;
            return id;
        }

        uint32_t onOpen(std::function<void(uint32_t clientId)> listener) const
        {
            return detail::registerClientListener(std::move(listener), &runtime_callbacks_t::onOpen);
        }

        uint32_t onClose(std::function<void(uint32_t clientId)> listener) const
        {
            return detail::registerClientListener(std::move(listener), &runtime_callbacks_t::onClose);
        }

        uint32_t onTask(std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> listener) const
        {
            return detail::registerEnvelopeListener(std::move(listener), &runtime_callbacks_t::onTask);
        }

        uint32_t onStream(std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> listener) const
        {
            return detail::registerEnvelopeListener(std::move(listener), &runtime_callbacks_t::onStream);
        }

        uint32_t onEvent(std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> listener) const
        {
            return detail::registerEnvelopeListener(std::move(listener), &runtime_callbacks_t::onEvent);
        }

        uint32_t onCancel(std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> listener) const
        {
            return detail::registerEnvelopeListener(std::move(listener), &runtime_callbacks_t::onCancel);
        }

        uint32_t onReply(std::function<void(uint32_t clientId, const runtime_envelope_t *envelope)> listener) const
        {
            return detail::registerEnvelopeListener(std::move(listener), &runtime_callbacks_t::onReply);
        }
#endif
    };

    typedef RuntimeHost Host;

    inline const RuntimeHost &host()
    {
        static const RuntimeHost s_instance;
        return s_instance;
    }
}

#endif
