/** 消息发送、同步收发缓冲区注册与溢出回复读取。 */
#include "connection-binding.h"
#include "node-conversion.h"
#include "task-manager/task-manager.h"

using namespace client_node;

napi_value ConnectionBinding::jsSendMsg(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value argv[2] = {nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    uint32_t clientId = 0U;
    const uint8_t *data = nullptr;
    uint32_t len = 0U;
    ConnectionBinding *self = binding(env);
    if (argc < 2 || self == nullptr || self->m_taskManager == nullptr || getUint32(env, argv[0], clientId) == false ||
        getBytes(env, argv[1], data, len) == false)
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
    if (argc < 2 || self == nullptr || self->m_taskManager == nullptr || getUint32(env, argv[0], clientId) == false ||
        getBytes(env, argv[1], data, len) == false)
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
    if (argc < 4 || self == nullptr || self->m_taskManager == nullptr || getUint32(env, argv[0], clientId) == false ||
        getBytes(env, argv[1], reqData, reqBufLen) == false || getUint32(env, argv[2], reqLen) == false ||
        reqLen == 0U || reqLen > reqBufLen || getMutableBytes(env, argv[3], replyData, replyCap) == false)
    {
        return int32Value(env, 0);
    }

    std::vector<uint8_t> overflow;
    const int32_t written = self->m_taskManager->sendSyncInto(clientId, reqData, reqLen, replyData, replyCap, overflow);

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

void ConnectionBinding::releaseSyncSlot(uint32_t slotId)
{
    if (slotId == 0U || slotId > this->m_syncSlots.size())
    {
        return;
    }
    SyncBufferSlot &slot = this->m_syncSlots[slotId - 1U];
    if (this->m_env != nullptr)
    {
        if (slot.reqRef != nullptr)
        {
            napi_delete_reference(this->m_env, slot.reqRef);
        }
        if (slot.replyRef != nullptr)
        {
            napi_delete_reference(this->m_env, slot.replyRef);
        }
    }
    slot = SyncBufferSlot{};
}

void ConnectionBinding::clearSyncBuffers()
{
    if (this->m_env != nullptr)
    {
        for (SyncBufferSlot &slot : this->m_syncSlots)
        {
            if (slot.reqRef != nullptr)
            {
                napi_delete_reference(this->m_env, slot.reqRef);
            }
            if (slot.replyRef != nullptr)
            {
                napi_delete_reference(this->m_env, slot.replyRef);
            }
        }
    }
    this->m_syncSlots.clear();
}

napi_value ConnectionBinding::jsRegisterSyncBuffers(napi_env env, napi_callback_info info)
{
    ConnectionBinding *self = binding(env);
    if (self == nullptr)
    {
        return int32Value(env, 0);
    }

    size_t argc = 3U;
    napi_value argv[3] = {nullptr, nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

    if (argc >= 1U && argv[0] != nullptr)
    {
        napi_valuetype firstType = napi_undefined;
        if (napi_typeof(env, argv[0], &firstType) == napi_ok && (firstType == napi_null || firstType == napi_undefined))
        {
            uint32_t slotId = 0U;
            if (argc >= 3U && getUint32(env, argv[2], slotId) && slotId > 0U)
            {
                self->releaseSyncSlot(slotId);
            }
            return int32Value(env, 0);
        }
    }

    uint8_t *reqData = nullptr;
    uint32_t reqCap = 0U;
    uint8_t *replyData = nullptr;
    uint32_t replyCap = 0U;
    if (argc < 2U || getMutableBytes(env, argv[0], reqData, reqCap) == false ||
        getMutableBytes(env, argv[1], replyData, replyCap) == false)
    {
        return int32Value(env, 0);
    }

    napi_ref reqRef = nullptr;
    napi_ref replyRef = nullptr;
    if (napi_create_reference(env, argv[0], 1, &reqRef) != napi_ok || reqRef == nullptr)
    {
        return int32Value(env, 0);
    }
    if (napi_create_reference(env, argv[1], 1, &replyRef) != napi_ok || replyRef == nullptr)
    {
        napi_delete_reference(env, reqRef);
        return int32Value(env, 0);
    }

    SyncBufferSlot newSlot;
    newSlot.reqRef = reqRef;
    newSlot.replyRef = replyRef;
    newSlot.reqData = reqData;
    newSlot.reqCap = reqCap;
    newSlot.replyData = replyData;
    newSlot.replyCap = replyCap;
    newSlot.active = true;

    for (size_t i = 0U; i < self->m_syncSlots.size(); ++i)
    {
        if (!self->m_syncSlots[i].active)
        {
            self->m_syncSlots[i] = newSlot;
            return int32Value(env, static_cast<int32_t>(i + 1U));
        }
    }
    self->m_syncSlots.push_back(newSlot);
    return int32Value(env, static_cast<int32_t>(self->m_syncSlots.size()));
}

napi_value ConnectionBinding::jsSendSyncFast(napi_env env, napi_callback_info info)
{
    size_t argc = 5U;
    napi_value argv[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    uint32_t clientId = 0U;
    uint32_t reqLen = 0U;
    int64_t taskId = 0;
    uint32_t frameVersion = 0U;
    uint32_t slotId = 0U;
    ConnectionBinding *self = binding(env);
    if (argc < 4U || self == nullptr || self->m_taskManager == nullptr || getUint32(env, argv[0], clientId) == false ||
        getUint32(env, argv[1], reqLen) == false || reqLen < envelope_header_size(0U) ||
        getInt64(env, argv[2], taskId) == false || taskId <= 0 || getUint32(env, argv[3], frameVersion) == false)
    {
        return int32Value(env, 0);
    }
    if (argc >= 5U && argv[4] != nullptr)
    {
        if (getUint32(env, argv[4], slotId) == false)
        {
            return int32Value(env, 0);
        }
    }
    else if (self->m_syncSlots.size() == 1U)
    {
        slotId = 1U;
    }
    if (slotId == 0U || slotId > self->m_syncSlots.size())
    {
        return int32Value(env, 0);
    }
    const SyncBufferSlot &slot = self->m_syncSlots[slotId - 1U];
    if (!slot.active || slot.reqData == nullptr || slot.replyData == nullptr || reqLen > slot.reqCap)
    {
        return int32Value(env, 0);
    }

    const uint8_t *reqData = slot.reqData;
    uint8_t *replyData = slot.replyData;
    const uint32_t replyCap = slot.replyCap;
    std::vector<uint8_t> overflow;
    const int32_t written = self->m_taskManager->sendSyncFast(clientId, reqData, reqLen, static_cast<uint64_t>(taskId),
                                                              frameVersion, replyData, replyCap, overflow);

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

napi_value ConnectionBinding::jsSendRequestSyncFast(napi_env env, napi_callback_info info)
{
    size_t argc = 8U;
    napi_value argv[8] = {};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

    ConnectionBinding *self = binding(env);
    uint32_t clientId = 0U;
    uint32_t slotId = 0U;
    int64_t taskId = 0;
    uint32_t flag = 0U;
    uint32_t causalityLo = 0U;
    uint32_t causalityHi = 0U;
    const uint8_t *payload = nullptr;
    uint32_t payloadLen = 0U;
    if (argc < 7U || self == nullptr || self->m_taskManager == nullptr || getUint32(env, argv[0], clientId) == false ||
        getUint32(env, argv[1], slotId) == false || getInt64(env, argv[2], taskId) == false || taskId <= 0 ||
        getUint32(env, argv[3], flag) == false || getUint32(env, argv[4], causalityLo) == false ||
        getUint32(env, argv[5], causalityHi) == false || getUint8ArrayBytes(env, argv[6], payload, payloadLen) == false)
    {
        return int32Value(env, -1);
    }
    if (slotId == 0U || slotId > self->m_syncSlots.size())
    {
        return int32Value(env, -1);
    }
    const SyncBufferSlot &slot = self->m_syncSlots[slotId - 1U];
    if (!slot.active || slot.reqData == nullptr || slot.reqCap < 8U || slot.replyData == nullptr)
    {
        return int32Value(env, -1);
    }

    uint8_t *destData = nullptr;
    uint32_t destCap = 0U;
    bool hasDest = false;
    if (argc >= 8U && argv[7] != nullptr)
    {
        napi_valuetype destType = napi_undefined;
        if (napi_typeof(env, argv[7], &destType) == napi_ok && destType != napi_undefined && destType != napi_null)
        {
            if (!getUint8ArrayMutableBytes(env, argv[7], destData, destCap))
            {
                return int32Value(env, -1);
            }
            hasDest = true;
        }
    }

    uint8_t *replyData = slot.replyData;
    const uint32_t replyCap = slot.replyCap;
    const uint32_t epochBefore = self->m_jsCallbackEpoch;
    const uint64_t causalityId = (static_cast<uint64_t>(causalityHi) << 32) | static_cast<uint64_t>(causalityLo);
    std::vector<uint8_t> overflow;
    const auto res = self->m_taskManager->sendPayloadSync(clientId, static_cast<uint64_t>(taskId), flag, causalityId,
                                                          payload, payloadLen, replyData, replyCap, hasDest, destData,
                                                          destCap, &self->m_jsCallbackEpoch, epochBefore, overflow);

    if (self->m_jsCallbackEpoch != epochBefore)
    {
        bool pendingException = false;
        if (napi_is_exception_pending(env, &pendingException) == napi_ok && pendingException == true)
        {
            return nullptr;
        }
    }

    /** 若同步等待期间 JS 回调调用了 destroy()，槽位已被释放，必须立即返回 -1 */
    if (res.payloadLen < 0 || self->m_taskManager == nullptr || slotId > self->m_syncSlots.size() ||
        !self->m_syncSlots[slotId - 1U].active)
    {
        return int32Value(env, -1);
    }

    uint8_t where = res.where;
    if (hasDest && where != 0U && self->m_jsCallbackEpoch != epochBefore)
    {
        uint8_t *recheckedDest = nullptr;
        uint32_t recheckedCap = 0U;
        if (getUint8ArrayMutableBytes(env, argv[7], recheckedDest, recheckedCap) &&
            static_cast<uint32_t>(res.payloadLen) <= recheckedCap)
        {
            if (res.payloadLen > 0)
            {
                const uint8_t *src = (where == 1U) ? replyData : overflow.data();
                if (src != nullptr)
                {
                    std::memcpy(recheckedDest, src, static_cast<size_t>(res.payloadLen));
                }
            }
            where = 0U;
            overflow.clear();
        }
    }

    if (where == 2U)
    {
        self->m_syncOverflow.swap(overflow);
    }

    uint8_t *meta = self->m_syncSlots[slotId - 1U].reqData;
    meta[0] = static_cast<uint8_t>(res.replyCtrl & 0xFFU);
    meta[1] = static_cast<uint8_t>((res.replyCtrl >> 8) & 0xFFU);
    meta[2] = where;
    meta[3] = 0U;
    meta[4] = static_cast<uint8_t>(res.replyFlag & 0xFFU);
    meta[5] = static_cast<uint8_t>((res.replyFlag >> 8) & 0xFFU);
    meta[6] = static_cast<uint8_t>((res.replyFlag >> 16) & 0xFFU);
    meta[7] = static_cast<uint8_t>((res.replyFlag >> 24) & 0xFFU);
    return int32Value(env, res.payloadLen);
}

napi_value ConnectionBinding::jsSendInlineSyncFast(napi_env env, napi_callback_info info)
{
    size_t argc = 4U;
    napi_value argv[4] = {};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

    ConnectionBinding *self = binding(env);
    uint32_t clientId = 0U;
    uint32_t slotId = 0U;
    uint32_t flag = 0U;
    uint32_t payloadLen = 0U;
    if (argc < 4U || self == nullptr || self->m_taskManager == nullptr || getUint32(env, argv[0], clientId) == false ||
        getUint32(env, argv[1], slotId) == false || getUint32(env, argv[2], flag) == false ||
        getUint32(env, argv[3], payloadLen) == false)
    {
        return int32Value(env, -1);
    }
    if (slotId == 0U || slotId > self->m_syncSlots.size())
    {
        return int32Value(env, -1);
    }
    const SyncBufferSlot &slot = self->m_syncSlots[slotId - 1U];
    if (!slot.active || slot.reqData == nullptr || slot.reqCap < 16U || payloadLen > slot.reqCap - 16U ||
        slot.replyData == nullptr)
    {
        return int32Value(env, -1);
    }

    uint32_t words[4];
    std::memcpy(words, slot.reqData, sizeof(words));
    const uint64_t taskId = (static_cast<uint64_t>(words[1]) << 32) | static_cast<uint64_t>(words[0]);
    const uint64_t causalityId = (static_cast<uint64_t>(words[3]) << 32) | static_cast<uint64_t>(words[2]);
    if (taskId == 0ULL)
    {
        return int32Value(env, -1);
    }
    const uint8_t *payload = payloadLen > 0U ? (slot.reqData + 16U) : nullptr;
    uint8_t *replyData = slot.replyData;
    const uint32_t replyCap = slot.replyCap;
    const uint32_t epochBefore = self->m_jsCallbackEpoch;

    std::vector<uint8_t> overflow;
    const auto res = self->m_taskManager->sendPayloadSync(clientId, taskId, flag, causalityId, payload, payloadLen,
                                                          replyData, replyCap, false, nullptr, 0U,
                                                          &self->m_jsCallbackEpoch, epochBefore, overflow);

    if (self->m_jsCallbackEpoch != epochBefore)
    {
        bool pendingException = false;
        if (napi_is_exception_pending(env, &pendingException) == napi_ok && pendingException == true)
        {
            return nullptr;
        }
    }

    /** 若同步等待期间 JS 回调调用了 destroy()，槽位已被释放，必须立即返回 -1 */
    if (res.payloadLen < 0 || self->m_taskManager == nullptr || slotId > self->m_syncSlots.size() ||
        !self->m_syncSlots[slotId - 1U].active)
    {
        return int32Value(env, -1);
    }

    if (res.where == 2U)
    {
        self->m_syncOverflow.swap(overflow);
    }

    uint8_t *meta = self->m_syncSlots[slotId - 1U].reqData;
    meta[0] = static_cast<uint8_t>(res.replyCtrl & 0xFFU);
    meta[1] = static_cast<uint8_t>((res.replyCtrl >> 8) & 0xFFU);
    meta[2] = res.where;
    meta[3] = 0U;
    return int32Value(env, res.payloadLen);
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
