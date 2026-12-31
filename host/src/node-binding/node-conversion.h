#ifndef RAPIDLINK_HOST_NODE_CONVERSION_H
#define RAPIDLINK_HOST_NODE_CONVERSION_H

#include <node_api.h>
#include "runtime-sdk.h"
#include <cmath>
#include <string>
#include <vector>
#include <cstdint>
#include <cstring>

/** Host 绑定的 JS 参数读取与返回值转换。 */
namespace host_node
{
    inline napi_value globalVal(napi_env env)
    {
        napi_value v = nullptr;
        napi_get_global(env, &v);
        return v;
    }

    inline napi_value undefinedVal(napi_env env)
    {
        napi_value v = nullptr;
        napi_get_undefined(env, &v);
        return v;
    }

    inline napi_value nullVal(napi_env env)
    {
        napi_value v = nullptr;
        napi_get_null(env, &v);
        return v;
    }

    inline napi_value boolVal(napi_env env, bool value)
    {
        napi_value v = nullptr;
        napi_get_boolean(env, value, &v);
        return v;
    }

    inline napi_value int32Val(napi_env env, int32_t value)
    {
        napi_value v = nullptr;
        napi_create_int32(env, value, &v);
        return v;
    }

    inline napi_value uint32Val(napi_env env, uint32_t value)
    {
        napi_value v = nullptr;
        napi_create_uint32(env, value, &v);
        return v;
    }

    inline napi_value stringVal(napi_env env, const char *str)
    {
        napi_value v = nullptr;
        napi_create_string_utf8(env, str != nullptr ? str : "", NAPI_AUTO_LENGTH, &v);
        return v;
    }

    constexpr double kMaxSafeInteger = 9007199254740991.0;

    inline napi_value uint64Val(napi_env env, uint64_t value)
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

    inline bool getUint64(napi_env env, napi_value value, uint64_t &out)
    {
        out = 0ULL;
        if (value == nullptr)
        {
            return false;
        }
        double d = 0.0;
        if (napi_get_value_double(env, value, &d) != napi_ok || !std::isfinite(d) || d < 0.0 || d > kMaxSafeInteger ||
            std::floor(d) != d)
        {
            return false;
        }
        out = static_cast<uint64_t>(d);
        return true;
    }

    inline bool getOptionalUint64(napi_env env, napi_value value, uint64_t &out)
    {
        out = 0ULL;
        if (value == nullptr)
        {
            return true;
        }
        napi_valuetype vtype = napi_undefined;
        if (napi_typeof(env, value, &vtype) != napi_ok)
        {
            return false;
        }
        if (vtype == napi_undefined || vtype == napi_null)
        {
            return true;
        }
        return getUint64(env, value, out);
    }

    inline bool getBytes(napi_env env, napi_value value, const uint8_t *&dataOut, uint32_t &lenOut)
    {
        dataOut = nullptr;
        lenOut = 0U;
        if (value == nullptr)
        {
            return true;
        }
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
            (type != napi_uint8_array && type != napi_uint8_clamped_array) || length > 0xffffffffU)
        {
            return false;
        }
        dataOut = length > 0U ? static_cast<const uint8_t *>(data) : nullptr;
        lenOut = static_cast<uint32_t>(length);
        return true;
    }

    /** 提取 Uint8Array 或 UTF-8 字符串为字节数组（null/undefined 视为空） */
    inline bool extractBytesOrString(napi_env env, napi_value value, std::vector<uint8_t> &out)
    {
        out.clear();
        if (value == nullptr)
        {
            return true;
        }
        napi_valuetype vtype = napi_undefined;
        if (napi_typeof(env, value, &vtype) != napi_ok)
        {
            return false;
        }
        if (vtype == napi_null || vtype == napi_undefined)
        {
            return true;
        }
        if (vtype == napi_string)
        {
            size_t len = 0U;
            if (napi_get_value_string_utf8(env, value, nullptr, 0, &len) != napi_ok)
            {
                return false;
            }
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
        if (!getBytes(env, value, ptr, len))
        {
            return false;
        }
        if (ptr != nullptr && len > 0U)
        {
            out.assign(ptr, ptr + len);
        }
        return true;
    }

    inline napi_value bytesToJs(napi_env env, const uint8_t *data, size_t len)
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

    /** 在同步反调结束后检查目标视图。无法复用时返回 nullptr，由 envelopeToJs 复制完整载荷。 */
    inline napi_value copyReplyInto(napi_env env, napi_value destination, const runtime_envelope_t &reply)
    {
        napi_typedarray_type type;
        size_t capacity = 0;
        size_t offset = 0;
        void *data = nullptr;
        napi_value buffer = nullptr;
        if (napi_get_typedarray_info(env, destination, &type, &capacity, &data, &buffer, &offset) != napi_ok ||
            type != napi_uint8_array || !data || capacity < reply.payloadLen)
        {
            return nullptr;
        }
        if (reply.payloadLen)
        {
            std::memcpy(data, reply.payload, reply.payloadLen);
        }
        if (reply.payloadLen == capacity)
        {
            return destination;
        }

        // 目标可能是大缓冲区中的子视图。保留原偏移，只暴露本次实际写入的区间。
        napi_value view = nullptr;
        napi_create_typedarray(env, napi_uint8_array, reply.payloadLen, buffer, offset, &view);
        return view;
    }

    inline napi_value envelopeToJs(napi_env env, const runtime_envelope_t &envelope, napi_value payloadView = nullptr)
    {
        napi_value envObj = nullptr;
        napi_create_object(env, &envObj);
        napi_set_named_property(env, envObj, "type", uint32Val(env, envelope.type));
        napi_set_named_property(env, envObj, "ctrl", uint32Val(env, envelope.ctrl));
        napi_set_named_property(env, envObj, "seq", uint64Val(env, envelope.seq));
        napi_set_named_property(env, envObj, "id", uint64Val(env, envelope.id));
        napi_set_named_property(env, envObj, "flag", uint32Val(env, envelope.flag));
        napi_value payload = payloadView ? payloadView : bytesToJs(env, envelope.payload, envelope.payloadLen);
        napi_set_named_property(env, envObj, "payload", payload);
        return envObj;
    }

    inline napi_value hostInfoToJs(napi_env env, const runtime_host_info_t &item)
    {
        napi_value obj = nullptr;
        napi_create_object(env, &obj);
        napi_set_named_property(env, obj, "hostPort", int32Val(env, item.hostPort));
        napi_set_named_property(env, obj, "processId", uint32Val(env, item.processId));
        napi_set_named_property(env, obj, "envelopeProtoVersion", uint32Val(env, item.envelopeProtoVersion));
        napi_set_named_property(env, obj, "hostType", stringVal(env, item.hostType));
        napi_set_named_property(env, obj, "metadata", bytesToJs(env, item.metadata, item.metadataSize));
        return obj;
    }

    inline napi_value clientInfoToJs(napi_env env, const runtime_client_info_t &item)
    {
        napi_value obj = nullptr;
        napi_create_object(env, &obj);
        napi_set_named_property(env, obj, "clientId", uint32Val(env, item.clientId));
        napi_set_named_property(env, obj, "processId", uint32Val(env, item.processId));
        napi_set_named_property(env, obj, "envelopeProtoVersion", uint32Val(env, item.envelopeProtoVersion));
        napi_set_named_property(env, obj, "metadata", bytesToJs(env, item.metadata, item.metadataSize));
        return obj;
    }
} // namespace host_node

#endif
