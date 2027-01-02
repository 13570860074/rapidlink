#ifndef RAPIDLINK_CLIENT_NODE_CONVERSION_H
#define RAPIDLINK_CLIENT_NODE_CONVERSION_H

#include <node_api.h>
#include "protocol/host-app-info.h"
#include <cstdint>
#include <cstring>

/** Client 绑定的 JS 参数读取与返回值转换。 */
namespace client_node
{
    inline napi_value globalValue(napi_env env)
    {
        napi_value value = nullptr;
        napi_get_global(env, &value);
        return value;
    }

    inline napi_value undefinedValue(napi_env env)
    {
        napi_value value = nullptr;
        napi_get_undefined(env, &value);
        return value;
    }

    inline napi_value nullValue(napi_env env)
    {
        napi_value value = nullptr;
        napi_get_null(env, &value);
        return value;
    }

    inline napi_value booleanValue(napi_env env, bool value)
    {
        napi_value result = nullptr;
        napi_get_boolean(env, value, &result);
        return result;
    }

    inline napi_value uint32Value(napi_env env, uint32_t value)
    {
        napi_value result = nullptr;
        napi_create_uint32(env, value, &result);
        return result;
    }

    inline napi_value int32Value(napi_env env, int32_t value)
    {
        napi_value result = nullptr;
        napi_create_int32(env, value, &result);
        return result;
    }

    inline bool getUint32(napi_env env, napi_value value, uint32_t &result)
    {
        return value != nullptr && napi_get_value_uint32(env, value, &result) == napi_ok;
    }

    inline bool getInt64(napi_env env, napi_value value, int64_t &result)
    {
        return value != nullptr && napi_get_value_int64(env, value, &result) == napi_ok;
    }

    inline bool getBool(napi_env env, napi_value value, bool &result)
    {
        return value != nullptr && napi_get_value_bool(env, value, &result) == napi_ok;
    }

    inline bool isJsFunction(napi_env env, napi_value value)
    {
        napi_valuetype type = napi_undefined;
        return value != nullptr && napi_typeof(env, value, &type) == napi_ok && type == napi_function;
    }

    inline bool getMutableBytes(napi_env env, napi_value value, uint8_t *&dataOut, uint32_t &lenOut)
    {
        dataOut = nullptr;
        lenOut = 0U;
        if (value == nullptr)
        {
            return false;
        }
        napi_typedarray_type type = napi_uint8_array;
        napi_value arrayBuffer = nullptr;
        size_t length = 0U;
        size_t offset = 0U;
        void *data = nullptr;
        if (napi_get_typedarray_info(env, value, &type, &length, &data, &arrayBuffer, &offset) != napi_ok ||
            (type != napi_uint8_array && type != napi_uint8_clamped_array) || length == 0U || length > 0xffffffffU)
        {
            return false;
        }
        dataOut = static_cast<uint8_t *>(data);
        lenOut = static_cast<uint32_t>(length);
        return true;
    }

    inline bool getBytes(napi_env env, napi_value value, const uint8_t *&dataOut, uint32_t &lenOut)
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

    inline bool getUint8ArrayMutableBytes(napi_env env, napi_value value, uint8_t *&dataOut, uint32_t &lenOut)
    {
        dataOut = nullptr;
        lenOut = 0U;
        if (value == nullptr)
        {
            return false;
        }
        napi_typedarray_type type = napi_uint8_array;
        napi_value arrayBuffer = nullptr;
        size_t length = 0U;
        size_t offset = 0U;
        void *data = nullptr;
        if (napi_get_typedarray_info(env, value, &type, &length, &data, &arrayBuffer, &offset) != napi_ok ||
            (type != napi_uint8_array && type != napi_uint8_clamped_array) || length > 0xffffffffU)
        {
            return false;
        }
        dataOut = length > 0U ? static_cast<uint8_t *>(data) : nullptr;
        lenOut = static_cast<uint32_t>(length);
        return true;
    }

    inline bool getUint8ArrayBytes(napi_env env, napi_value value, const uint8_t *&dataOut, uint32_t &lenOut)
    {
        uint8_t *mutableData = nullptr;
        if (!getUint8ArrayMutableBytes(env, value, mutableData, lenOut))
        {
            dataOut = nullptr;
            return false;
        }
        dataOut = mutableData;
        return true;
    }

    inline napi_value bytesToJs(napi_env env, const uint8_t *data, uint32_t len)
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

    /** 将握手得到的 HostAppInfo（含 metadata）转为 JS 对象 */
    inline napi_value hostAppToJs(napi_env env, const HostAppInfo &app)
    {
        napi_value obj = nullptr;
        napi_create_object(env, &obj);
        napi_value typeVal = nullptr;
        napi_create_string_utf8(env, app.hostType.c_str(), app.hostType.size(), &typeVal);

        napi_set_named_property(env, obj, "hostPort", int32Value(env, app.hostPort));
        napi_set_named_property(env, obj, "hostType", typeVal);
        napi_set_named_property(env, obj, "processId", uint32Value(env, app.processId));
        napi_set_named_property(env, obj, "envelopeProtoVersion", uint32Value(env, app.envelopeProtoVersion));
        if (app.syncFlag)
        {
            napi_set_named_property(env, obj, "syncFlag", booleanValue(env, true));
        }
        napi_set_named_property(env, obj, "metadata",
                                bytesToJs(env, app.metadata.empty() ? nullptr : app.metadata.data(),
                                          static_cast<uint32_t>(app.metadata.size())));
        return obj;
    }
} // namespace client_node

#endif
