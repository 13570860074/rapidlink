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

    const uint8_t *reqData = nullptr;
    uint32_t reqCap = 0U;
    uint8_t *replyData = nullptr;
    uint32_t replyCap = 0U;
    if (argc < 2U || getBytes(env, argv[0], reqData, reqCap) == false ||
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
