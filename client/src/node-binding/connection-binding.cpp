/** 连接生命周期、宿主发现及 Node 模块导出。 */
#include "connection-binding.h"
#include "protocol/wire-limits.h"
#include "protocol/runtime-types.h"
#include "node-conversion.h"
#include "envelope.h"
#include "host-manager/host-manager.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"
#include "system-manager/system-manager.h"
#include <atomic>
#include <string>

using namespace client_node;

namespace
{
    /** Application 只绑定一个 libuv 循环，直到所属 Node 环境退出才允许其他 Worker 接管。 */
    std::atomic_flag g_environmentInUse = ATOMIC_FLAG_INIT;

    bool initApplication(Application *app, uv_loop_t *loop)
    {
        if (app->systemManager())
            return true;
        auto system = std::make_unique<SystemManager>();
        if (!system->threadDispatchService()->start(loop))
            return false;
        app->onInit(std::move(system));
        return true;
    }

    /** 等 libuv 关闭回调执行完再允许 Node 卸载扩展，涵盖 Worker 被强制终止的情况。 */
    void cleanupBinding(napi_async_cleanup_hook_handle hook, void *data)
    {
        /** 析构时先解绑监听器，仍需访问 Application 的调度服务。 */
        delete static_cast<ConnectionBinding *>(data);
        Application::destroy();
        ThreadDispatchService::afterPendingCloses(
            [](void *handle) {
                g_environmentInUse.clear();
                napi_remove_async_cleanup_hook(static_cast<napi_async_cleanup_hook_handle>(handle));
            },
            hook);
    }
} // namespace

ConnectionBinding *ConnectionBinding::binding(napi_env env)
{
    void *data = nullptr;
    return napi_get_instance_data(env, &data) == napi_ok ? static_cast<ConnectionBinding *>(data) : nullptr;
}

ConnectionBinding::ConnectionBinding() = default;

ConnectionBinding::~ConnectionBinding()
{
    this->dispose();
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
        if (!initApplication(app, loop))
            return undefinedValue(env);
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
    size_t argc = 4;
    napi_value argv[4] = {};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    auto failImmediately = [env, argc, &argv]() -> napi_value {
        if (argc >= 2 && isJsFunction(env, argv[1]) == true)
        {
            napi_value cbArgv[2] = {uint32Value(env, 0U), nullValue(env)};
            napi_call_function(env, globalValue(env), argv[1], 2U, cbArgv, nullptr);
        }
        return undefinedValue(env);
    };

    uint32_t port = 0U;
    bool probe = false;
    std::vector<uint8_t> metadata;
    ConnectionBinding *self = binding(env);
    Application *app = Application::instance();
    if (argc < 2 || self == nullptr || app == nullptr || app->connectManager() == nullptr ||
        getUint32(env, argv[0], port) == false)
    {
        return failImmediately();
    }
    if (argc >= 3 && argv[2] != nullptr)
    {
        napi_valuetype probeType = napi_undefined;
        if (napi_typeof(env, argv[2], &probeType) == napi_ok && probeType != napi_undefined)
        {
            getBool(env, argv[2], probe);
        }
    }
    if (argc >= 4 && argv[3] != nullptr)
    {
        napi_valuetype dataType = napi_undefined;
        if (napi_typeof(env, argv[3], &dataType) == napi_ok && dataType != napi_undefined && dataType != napi_null)
        {
            bool isTyped = false;
            if (napi_is_typedarray(env, argv[3], &isTyped) != napi_ok || !isTyped)
            {
                return failImmediately();
            }
            napi_typedarray_type taType = napi_uint8_array;
            napi_value ab = nullptr;
            size_t taLen = 0U;
            size_t taOffset = 0U;
            void *taData = nullptr;
            if (napi_get_typedarray_info(env, argv[3], &taType, &taLen, &taData, &ab, &taOffset) != napi_ok ||
                (taType != napi_uint8_array && taType != napi_uint8_clamped_array) ||
                taLen > rapidlink::kMaxMetadataSize)
            {
                return failImmediately();
            }
            if (taLen > 0U && taData != nullptr)
            {
                const uint8_t *bytes = static_cast<const uint8_t *>(taData);
                metadata.assign(bytes, bytes + taLen);
            }
        }
    }
    napi_ref cbRef = self->trackBindCallback(env, argv[1], probe);
    app->connectManager()->bind(port, reinterpret_cast<uintptr_t>(cbRef), probe, metadata);
    return undefinedValue(env);
}

napi_value ConnectionBinding::jsCloseChannel(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    uint32_t clientId = 0U;
    Application *app = Application::instance();
    if (argc > 0 && app != nullptr && app->connectManager() != nullptr && getUint32(env, argv[0], clientId))
    {
        if (ConnectionBinding *self = binding(env))
        {
            self->m_hostListeners.erase(clientId);
        }
        app->connectManager()->close(clientId);
    }
    return undefinedValue(env);
}

napi_value ConnectionBinding::jsRunHostAppsString(napi_env env, napi_callback_info)
{
    Application *app = Application::instance();
    const std::string json = (app != nullptr && app->hostManager() != nullptr) ? app->hostManager()->runHostAppsString()
                                                                               : HostManager::emptyHostsJson();
    napi_value result = nullptr;
    napi_create_string_utf8(env, json.c_str(), json.size(), &result);
    return result;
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
        {"abiVersion", nullptr,
         [](napi_env e, napi_callback_info) { return uint32Value(e, RAPIDLINK_SDK_ABI_VERSION); }, nullptr, nullptr,
         nullptr, napi_default, nullptr},
        {"envelopeVersion", nullptr,
         [](napi_env e, napi_callback_info) { return uint32Value(e, envelope_proto_version()); }, nullptr, nullptr,
         nullptr, napi_default, nullptr},
        {"init", nullptr, jsInit, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"destroy", nullptr, jsDestroy, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"bindChannel", nullptr, jsBindChannel, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"closeChannel", nullptr, jsCloseChannel, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendMsg", nullptr, jsSendMsg, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendSync", nullptr, jsSendSync, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendSyncInto", nullptr, jsSendSyncInto, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"registerSyncBuffers", nullptr, jsRegisterSyncBuffers, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendSyncFast", nullptr, jsSendSyncFast, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendRequestSyncFast", nullptr, jsSendRequestSyncFast, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"sendInlineSyncFast", nullptr, jsSendInlineSyncFast, nullptr, nullptr, nullptr, napi_default, nullptr},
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
    if (napi_get_uv_event_loop(env, &loop) != napi_ok || loop == nullptr)
    {
        napi_throw_error(env, nullptr, "RapidLink Client requires a Node.js event loop.");
        return;
    }
    if (g_environmentInUse.test_and_set())
    {
        napi_throw_error(env, "ERR_RAPIDLINK_NATIVE_IN_USE",
                         "RapidLink Client native module is already in use by another Node.js environment.");
        return;
    }
    ConnectionBinding *instance = new ConnectionBinding();
    if (napi_set_instance_data(env, instance, nullptr, nullptr) != napi_ok ||
        napi_add_async_cleanup_hook(env, cleanupBinding, instance, nullptr) != napi_ok)
    {
        napi_set_instance_data(env, nullptr, nullptr, nullptr);
        delete instance;
        g_environmentInUse.clear();
        napi_throw_error(env, nullptr, "Failed to register the RapidLink Client environment.");
        return;
    }
    if (!initApplication(Application::instance(), loop))
    {
        napi_throw_error(env, nullptr, "Failed to start the RapidLink event loop.");
        return;
    }
    instance->attach(Application::instance()->taskManager(), Application::instance()->eventManager());
    instance->define(env, exports);
}
