/** runtime_node N-API 入口：将 C++ RapidLink Host 服务端封装为 Node.js / Electron 原生扩展 */
#include "node-callbacks.h"
#include "node-conversion.h"

namespace
{
    using namespace host_node;

    napi_value jsAbiVersion(napi_env env, napi_callback_info)
    {
        return uint32Val(env, runtime_abi_version());
    }
    napi_value jsEnvelopeVersion(napi_env env, napi_callback_info)
    {
        return uint32Val(env, runtime_envelope_version());
    }
    napi_value jsIsInSyncWait(napi_env env, napi_callback_info)
    {
        return boolVal(env, runtime_is_in_sync_wait() == RUNTIME_SDK_TRUE);
    }

    napi_value jsHostInfo(napi_env env, napi_callback_info)
    {
        runtime_host_info_t *info = nullptr;
        if (runtime_host_info(&info) != RUNTIME_SDK_TRUE || info == nullptr)
        {
            napi_value nullResult = nullptr;
            napi_get_null(env, &nullResult);
            return nullResult;
        }
        napi_value obj = hostInfoToJs(env, *info);
        runtime_free(info);
        return obj;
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
            napi_set_element(env, arr, i, hostInfoToJs(env, items[i]));
        }
        runtime_free(items);
        return arr;
    }

    napi_value jsClientInfo(napi_env env, napi_callback_info info)
    {
        size_t argc = 1;
        napi_value argv[1] = {nullptr};
        napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
        uint32_t clientId = 0U;
        if (argc < 1 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok || clientId == 0U)
        {
            return nullVal(env);
        }
        runtime_client_info_t *client = nullptr;
        if (runtime_client_info(clientId, &client) != RUNTIME_SDK_TRUE || client == nullptr)
        {
            return nullVal(env);
        }
        napi_value obj = clientInfoToJs(env, *client);
        runtime_free(client);
        return obj;
    }

    napi_value jsListClients(napi_env env, napi_callback_info)
    {
        runtime_client_info_t *items = nullptr;
        uint32_t count = 0U;
        napi_value arr = nullptr;
        napi_create_array(env, &arr);
        if (runtime_list_clients(&items, &count) != RUNTIME_SDK_TRUE || items == nullptr || count == 0U)
        {
            return arr;
        }
        for (uint32_t i = 0U; i < count; ++i)
        {
            napi_set_element(env, arr, i, clientInfoToJs(env, items[i]));
        }
        runtime_free(items);
        return arr;
    }

    napi_value jsInit(napi_env env, napi_callback_info info)
    {
        FRuntimeNodeState *state = getState(env);
        if (state == nullptr)
        {
            return boolVal(env, false);
        }

        std::string hostType;
        std::vector<uint8_t> metadata;
        bool hasMetadata = false;

        size_t argc = 1;
        napi_value argv[1] = {nullptr};
        napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
        if (argc >= 1 && argv[0] != nullptr)
        {
            napi_valuetype argType = napi_undefined;
            if (napi_typeof(env, argv[0], &argType) == napi_ok && argType == napi_object)
            {
                napi_value hostTypeProp = nullptr;
                if (napi_get_named_property(env, argv[0], "hostType", &hostTypeProp) == napi_ok &&
                    hostTypeProp != nullptr)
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
                bool hasProp = false;
                if (napi_has_named_property(env, argv[0], "metadata", &hasProp) == napi_ok && hasProp)
                {
                    napi_value metadataProp = nullptr;
                    if (napi_get_named_property(env, argv[0], "metadata", &metadataProp) == napi_ok &&
                        metadataProp != nullptr)
                    {
                        napi_valuetype dt = napi_undefined;
                        if (napi_typeof(env, metadataProp, &dt) == napi_ok && dt != napi_undefined)
                        {
                            if (!extractBytesOrString(env, metadataProp, metadata))
                            {
                                return boolVal(env, false);
                            }
                            hasMetadata = true;
                        }
                    }
                }
            }
        }

        runtime_init_options_t options = {};
        options.hostType = hostType.empty() ? nullptr : hostType.c_str();
        if (hasMetadata)
        {
            options.metadata = metadata.empty() ? nullptr : metadata.data();
            options.metadataSize = static_cast<uint32_t>(metadata.size());
        }

        return boolVal(env, state->start(options));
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

    napi_value jsTask(napi_env env, napi_callback_info info)
    {
        size_t argc = 3;
        napi_value argv[3] = {nullptr, nullptr, nullptr};
        napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
        uint32_t clientId = 0U;
        uint32_t flag = 0U;
        const uint8_t *payload = nullptr;
        uint32_t payloadLen = 0U;
        if (argc < 2 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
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
        if (argc < 2 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
            napi_get_value_uint32(env, argv[1], &flag) != napi_ok ||
            !getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
        {
            return uint64Val(env, 0ULL);
        }
        runtime_task_options_t options = {clientId, flag, payloadLen, payload};

        napi_valuetype cbType = napi_undefined;
        if (argc >= 4 && argv[3] != nullptr && napi_typeof(env, argv[3], &cbType) == napi_ok && cbType == napi_function)
        {
            FRuntimeNodeState *state = getState(env);
            if (state == nullptr)
            {
                return uint64Val(env, 0ULL);
            }
            napi_ref ref = nullptr;
            if (napi_create_reference(env, argv[3], 1, &ref) != napi_ok)
            {
                return uint64Val(env, 0ULL);
            }
            FJsAsyncCallback *ctx = new FJsAsyncCallback{state, env, ref};
            const uint64_t taskId = runtime_async_task(&options, onNativeAsyncCallback, ctx);
            if (taskId == 0ULL)
            {
                napi_delete_reference(env, ref);
                delete ctx;
            }
            return uint64Val(env, taskId);
        }
        return uint64Val(env, runtime_async_task(&options, nullptr, nullptr));
    }

    napi_value jsCloseClient(napi_env env, napi_callback_info info)
    {
        size_t argc = 1;
        napi_value argv[1] = {nullptr};
        napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
        uint32_t clientId = 0U;
        if (argc < 1 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok || clientId == 0U)
        {
            return boolVal(env, false);
        }
        return boolVal(env, runtime_close_client(clientId) == RUNTIME_SDK_TRUE);
    }

    napi_value jsIsFastChannel(napi_env env, napi_callback_info info)
    {
        size_t argc = 1;
        napi_value arg = nullptr;
        napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr);
        uint32_t id = 0;
        return boolVal(env, argc && napi_get_value_uint32(env, arg, &id) == napi_ok &&
                                runtime_is_fast_channel(id) == RUNTIME_SDK_TRUE);
    }

    napi_value jsTaskSync(napi_env env, napi_callback_info info)
    {
        size_t argc = 4;
        napi_value argv[4] = {};
        napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
        uint32_t clientId = 0U;
        uint32_t flag = 0U;
        const uint8_t *payload = nullptr;
        uint32_t payloadLen = 0U;
        if (argc < 2 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
            napi_get_value_uint32(env, argv[1], &flag) != napi_ok ||
            !getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
        {
            return nullVal(env);
        }
        runtime_task_options_t options = {clientId, flag, payloadLen, payload};
        // 同步反调可以转移 JS ArrayBuffer。每层使用独立的小缓冲，返回后再读取目标视图。
        uint8_t scratch[2048];
        runtime_reply_buffer_t out = {scratch, sizeof(scratch), {}, nullptr};
        if (runtime_sync_task(&options, &out) != RUNTIME_SDK_TRUE)
        {
            runtime_free(out.overflow);
            return nullVal(env);
        }
        napi_value payloadView = argc >= 4 ? copyReplyInto(env, argv[3], out.reply) : nullptr;
        napi_value result = envelopeToJs(env, out.reply, payloadView);
        runtime_free(out.overflow);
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
        if (argc >= 3 && argv[2] != nullptr)
        {
            napi_get_value_uint32(env, argv[2], &streamType);
        }
        if (argc >= 4 && argv[3] != nullptr)
        {
            napi_get_value_uint32(env, argv[3], &flag);
        }
        if (!getBytes(env, argc >= 5 ? argv[4] : nullptr, payload, payloadLen))
        {
            return uint64Val(env, 0ULL);
        }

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
        if (argc >= 3 && argv[2] != nullptr)
        {
            napi_get_value_uint32(env, argv[2], &streamType);
        }
        if (argc >= 4 && argv[3] != nullptr)
        {
            napi_get_value_uint32(env, argv[3], &flag);
        }
        if (!getBytes(env, argc >= 5 ? argv[4] : nullptr, payload, payloadLen))
        {
            return boolVal(env, false);
        }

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
            if (state == nullptr)
            {
                return boolVal(env, false);
            }
            napi_ref ref = nullptr;
            if (napi_create_reference(env, argv[5], 1, &ref) != napi_ok)
            {
                return boolVal(env, false);
            }
            FJsAsyncCallback *ctx = new FJsAsyncCallback{state, env, ref};
            const runtime_sdk_bool_t ok = runtime_async_stream(&options, onNativeAsyncCallback, ctx);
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
        if (argc >= 3 && argv[2] != nullptr)
        {
            napi_get_value_uint32(env, argv[2], &streamType);
        }
        if (argc >= 4 && argv[3] != nullptr)
        {
            napi_get_value_uint32(env, argv[3], &flag);
        }
        if (!getBytes(env, argc >= 5 ? argv[4] : nullptr, payload, payloadLen))
        {
            return nullVal(env);
        }

        runtime_stream_options_t options = {};
        options.clientId = clientId;
        options.taskId = taskId;
        options.flag = flag;
        options.type = static_cast<runtime_stream_type_t>(streamType);
        options.payloadLen = payloadLen;
        options.payload = payload;

        runtime_envelope_t *reply = nullptr;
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
        if (argc < 2 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok || !getUint64(env, argv[1], taskId) ||
            !getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen) ||
            !getOptionalUint64(env, argc >= 4 ? argv[3] : nullptr, seq))
        {
            return boolVal(env, false);
        }
        runtime_reply_options_t options = {clientId, taskId, seq, payloadLen, payload};
        return boolVal(env, runtime_reply(&options) == RUNTIME_SDK_TRUE);
    }

    napi_value jsReplyError(napi_env env, napi_callback_info info)
    {
        size_t argc = 4;
        napi_value argv[4] = {nullptr, nullptr, nullptr, nullptr};
        napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
        uint32_t clientId = 0U;
        uint64_t taskId = 0ULL;
        uint64_t seq = 0ULL;
        const uint8_t *payload = nullptr;
        uint32_t payloadLen = 0U;
        if (argc < 2 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok || !getUint64(env, argv[1], taskId) ||
            !getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen) ||
            !getOptionalUint64(env, argc >= 4 ? argv[3] : nullptr, seq))
        {
            return boolVal(env, false);
        }
        runtime_reply_options_t options = {clientId, taskId, seq, payloadLen, payload};
        return boolVal(env, runtime_reply_error(&options) == RUNTIME_SDK_TRUE);
    }

    napi_value jsCancel(napi_env env, napi_callback_info info)
    {
        size_t argc = 4;
        napi_value argv[4] = {nullptr, nullptr, nullptr, nullptr};
        napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
        uint32_t clientId = 0U;
        uint64_t taskId = 0ULL;
        uint64_t seq = 0ULL;
        const uint8_t *payload = nullptr;
        uint32_t payloadLen = 0U;
        if (argc < 2 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok || !getUint64(env, argv[1], taskId) ||
            !getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen) ||
            !getOptionalUint64(env, argc >= 4 ? argv[3] : nullptr, seq))
        {
            return boolVal(env, false);
        }
        runtime_cancel_options_t options = {clientId, taskId, seq, payloadLen, payload};
        return boolVal(env, runtime_cancel(&options) == RUNTIME_SDK_TRUE);
    }

    napi_value jsEventCount(napi_env env, napi_callback_info info)
    {
        size_t argc = 1;
        napi_value argv[1] = {nullptr};
        napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
        uint32_t flag = 0U;
        if (argc >= 1 && argv[0] != nullptr)
        {
            napi_get_value_uint32(env, argv[0], &flag);
        }
        return uint32Val(env, runtime_event_count(flag));
    }

    napi_value jsEventEnvelopes(napi_env env, napi_callback_info info)
    {
        size_t argc = 1;
        napi_value argv[1] = {nullptr};
        napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
        uint32_t flag = 0U;
        if (argc >= 1 && argv[0] != nullptr)
        {
            napi_get_value_uint32(env, argv[0], &flag);
        }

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
            napi_set_named_property(env, itemObj, "type", uint32Val(env, items[i].type));
            napi_set_named_property(env, itemObj, "ctrl", uint32Val(env, items[i].ctrl));
            napi_set_named_property(env, itemObj, "seq", uint64Val(env, items[i].seq));
            napi_set_named_property(env, itemObj, "id", uint64Val(env, items[i].id));
            napi_set_named_property(env, itemObj, "flag", uint32Val(env, items[i].flag));
            napi_set_named_property(env, itemObj, "payload", bytesToJs(env, items[i].payload, items[i].payloadLen));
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
        if (argc < 2 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
            !getUint64(env, argv[1], eventId) || !getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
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
        if (argc < 2 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
            !getUint64(env, argv[1], eventId) || !getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
        {
            return boolVal(env, false);
        }
        runtime_event_options_t options = {clientId, eventId, payloadLen, payload};

        napi_valuetype cbType = napi_undefined;
        if (argc >= 4 && argv[3] != nullptr && napi_typeof(env, argv[3], &cbType) == napi_ok && cbType == napi_function)
        {
            FRuntimeNodeState *state = getState(env);
            if (state == nullptr)
            {
                return boolVal(env, false);
            }
            napi_ref ref = nullptr;
            if (napi_create_reference(env, argv[3], 1, &ref) != napi_ok)
            {
                return boolVal(env, false);
            }
            FJsAsyncCallback *ctx = new FJsAsyncCallback{state, env, ref};
            const runtime_sdk_bool_t ok = runtime_async_event(&options, onNativeAsyncCallback, ctx);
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
        if (argc < 2 || napi_get_value_uint32(env, argv[0], &clientId) != napi_ok ||
            !getUint64(env, argv[1], eventId) || !getBytes(env, argc >= 3 ? argv[2] : nullptr, payload, payloadLen))
        {
            return nullVal(env);
        }
        runtime_event_options_t options = {clientId, eventId, payloadLen, payload};
        runtime_envelope_t *reply = nullptr;
        if (runtime_sync_event(&options, &reply) != RUNTIME_SDK_TRUE || reply == nullptr)
        {
            runtime_free(reply);
            return nullVal(env);
        }
        napi_value out = envelopeToJs(env, *reply);
        runtime_free(reply);
        return out;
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
            {"isFastChannel", nullptr, jsIsFastChannel, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"isInSyncWait", nullptr, jsIsInSyncWait, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"hostInfo", nullptr, jsHostInfo, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"listHosts", nullptr, jsListHosts, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"clientInfo", nullptr, jsClientInfo, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"listClients", nullptr, jsListClients, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"closeClient", nullptr, jsCloseClient, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"init", nullptr, jsInit, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"destroy", nullptr, jsDestroy, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"task", nullptr, jsTask, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"taskAsync", nullptr, jsTaskAsync, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"taskSync", nullptr, jsTaskSync, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"stream", nullptr, jsStream, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"streamAsync", nullptr, jsStreamAsync, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"streamSync", nullptr, jsStreamSync, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"reply", nullptr, jsReply, nullptr, nullptr, nullptr, napi_default, nullptr},
            {"replyError", nullptr, jsReplyError, nullptr, nullptr, nullptr, napi_default, nullptr},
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
} // namespace

NAPI_MODULE(runtime_node, initAddon)
