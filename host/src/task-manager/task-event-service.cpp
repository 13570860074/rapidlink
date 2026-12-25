#include "task-event-service.h"
#include "runtime-api/runtime-internal.h"
#include "task-manager.h"
#include <cstdlib>
#include <cstring>

namespace runtime
{

FTaskEventService::FTaskEventService(FTaskManager *taskManager)
    : m_taskManager(taskManager)
{
}

FTaskEventService::~FTaskEventService()
{
}

FTaskEventService::FEventSubscription *FTaskEventService::findSubscription(uint32_t clientId, uint64_t eventId)
{
    if (clientId == 0U || eventId == 0ULL)
    {
        return NULL;
    }
    for (FEventSubscription &item : this->m_events)
    {
        if (item.clientId == clientId && item.envelope.id == eventId)
        {
            return &item;
        }
    }
    return NULL;
}

const FTaskEventService::FEventSubscription *FTaskEventService::findSubscription(uint32_t clientId, uint64_t eventId) const
{
    if (clientId == 0U || eventId == 0ULL)
    {
        return NULL;
    }
    for (const FEventSubscription &item : this->m_events)
    {
        if (item.clientId == clientId && item.envelope.id == eventId)
        {
            return &item;
        }
    }
    return NULL;
}

/** 处理客户端入站 EVENT 帧（OPEN 登记或就地刷新过滤载荷，END 注销），并派发 onEvent */
void FTaskEventService::handleEvent(uint32_t clientId, const envelope_t *envelope)
{
    if (envelope == NULL)
    {
        return;
    }

    if ((envelope->ctrl & ENVELOPE_CTRL_OPEN) != 0U)
    {
        if (envelope->id != 0ULL)
        {
            FEventSubscription *existing = this->findSubscription(clientId, envelope->id);
            if (existing != NULL)
            {
                existing->envelope = *envelope;
                if (envelope->payload != NULL && envelope->payloadLen > 0U)
                {
                    existing->payload.assign(envelope->payload, envelope->payload + envelope->payloadLen);
                    existing->envelope.payload = existing->payload.data();
                    existing->envelope.payloadLen = static_cast<uint32_t>(existing->payload.size());
                }
                else
                {
                    existing->payload.clear();
                    existing->envelope.payload = NULL;
                    existing->envelope.payloadLen = 0U;
                }
            }
            else
            {
                FEventSubscription added = {};
                added.clientId = clientId;
                added.envelope = *envelope;
                if (envelope->payload != NULL && envelope->payloadLen > 0U)
                {
                    added.payload.assign(envelope->payload, envelope->payload + envelope->payloadLen);
                    added.envelope.payload = added.payload.data();
                    added.envelope.payloadLen = static_cast<uint32_t>(added.payload.size());
                }
                else
                {
                    added.envelope.payload = NULL;
                    added.envelope.payloadLen = 0U;
                }
                this->m_events.push_back(std::move(added));
            }
        }
        runtime_dispatch_event(clientId, envelope);
        return;
    }

    if ((envelope->ctrl & ENVELOPE_CTRL_END) != 0U)
    {
        envelope_t endEnv = *envelope;
        for (auto it = this->m_events.begin(); it != this->m_events.end(); ++it)
        {
            if (it->clientId == clientId && it->envelope.id == envelope->id)
            {
                if (endEnv.flag == 0U)
                {
                    endEnv.flag = it->envelope.flag;
                }
                this->m_events.erase(it);
                break;
            }
        }
        runtime_dispatch_event(clientId, &endEnv);
        return;
    }

    runtime_dispatch_event(clientId, envelope);
}

/** 清理断开连接的全部事件订阅并逐个派发 EVENT | END 到 onEvent */
void FTaskEventService::unregisterClient(uint32_t clientId)
{
    std::vector<FEventSubscription> closedEvents;
    for (auto it = this->m_events.begin(); it != this->m_events.end();)
    {
        if (it->clientId == clientId)
        {
            closedEvents.push_back(std::move(*it));
            it = this->m_events.erase(it);
        }
        else
        {
            ++it;
        }
    }

    for (FEventSubscription &entry : closedEvents)
    {
        envelope_t endEnv = entry.envelope;
        endEnv.type = ENVELOPE_MESSAGE_EVENT;
        endEnv.ctrl = ENVELOPE_CTRL_END;
        endEnv.payload = entry.payload.empty() ? NULL : entry.payload.data();
        endEnv.payloadLen = static_cast<uint32_t>(entry.payload.size());
        runtime_dispatch_event(entry.clientId, &endEnv);
    }
}

/** 查询指定事件当前订阅数 */
uint32_t FTaskEventService::eventCount(uint32_t flag)
{
    if (!this->m_taskManager->isMainThread())
    {
        return 0U;
    }
    if (flag == 0U)
    {
        return static_cast<uint32_t>(this->m_events.size());
    }

    uint32_t count = 0U;
    for (const FEventSubscription &item : this->m_events)
    {
        if (item.envelope.flag == flag)
        {
            ++count;
        }
    }
    return count;
}

/** 查询指定 flag 的全部事件订阅快照（flag=0 返回全部，单块连续分配） */
bool FTaskEventService::eventEnvelopes(uint32_t flag, runtime_event_item_t **outItems, uint32_t *outCount)
{
    if (outItems == NULL || outCount == NULL)
    {
        return false;
    }
    *outItems = NULL;
    *outCount = 0U;
    if (!this->m_taskManager->isMainThread())
    {
        return false;
    }

    uint32_t matchedCount = 0U;
    size_t totalPayloadBytes = 0U;
    for (const FEventSubscription &item : this->m_events)
    {
        if (flag == 0U || item.envelope.flag == flag)
        {
            ++matchedCount;
            if (item.payload.size() > SIZE_MAX - totalPayloadBytes)
            {
                return false;
            }
            totalPayloadBytes += item.payload.size();
        }
    }
    if (matchedCount == 0U)
    {
        return true;
    }
    if (static_cast<size_t>(matchedCount) > (SIZE_MAX - totalPayloadBytes) / sizeof(runtime_event_item_t))
    {
        return false;
    }

    const size_t itemsBytes = sizeof(runtime_event_item_t) * static_cast<size_t>(matchedCount);
    const size_t totalBytes = itemsBytes + totalPayloadBytes;
    uint8_t *raw = static_cast<uint8_t *>(std::malloc(totalBytes));
    if (raw == NULL)
    {
        return false;
    }
    std::memset(raw, 0, itemsBytes);

    runtime_event_item_t *items = reinterpret_cast<runtime_event_item_t *>(raw);
    uint8_t *payloadCursor = raw + itemsBytes;
    uint32_t idx = 0U;
    for (const FEventSubscription &item : this->m_events)
    {
        if (flag != 0U && item.envelope.flag != flag)
        {
            continue;
        }
        items[idx].clientId = item.clientId;
        items[idx].version = item.envelope.version;
        items[idx].type = item.envelope.type;
        items[idx].ctrl = item.envelope.ctrl;
        items[idx].id = item.envelope.id;
        items[idx].seq = item.envelope.seq;
        items[idx].flag = item.envelope.flag;
        if (!item.payload.empty())
        {
            std::memcpy(payloadCursor, item.payload.data(), item.payload.size());
            items[idx].payload = payloadCursor;
            items[idx].payloadLen = static_cast<uint32_t>(item.payload.size());
            payloadCursor += item.payload.size();
        }
        else
        {
            items[idx].payload = NULL;
            items[idx].payloadLen = 0U;
        }
        ++idx;
    }

    *outItems = items;
    *outCount = matchedCount;
    return true;
}

/** 单向触发指定事件订阅 */
bool FTaskEventService::emit(const runtime_event_options_t &options)
{
    if (!this->m_taskManager->isMainThread())
    {
        return false;
    }
    FEventSubscription *target = this->findSubscription(options.clientId, options.eventId);
    if (target == NULL)
    {
        return false;
    }

    envelope_t envelope = {};
    envelope.type = ENVELOPE_MESSAGE_EVENT;
    envelope.ctrl = ENVELOPE_CTRL_NONE;
    envelope.seq = this->m_taskManager->nextId();
    envelope.id = target->envelope.id;
    envelope.flag = target->envelope.flag;
    envelope.payload = options.payload;
    envelope.payloadLen = options.payloadLen;
    return this->m_taskManager->send(target->clientId, envelope);
}

/** 异步触发指定事件订阅并可选注册回复回调 */
bool FTaskEventService::asyncEmit(const runtime_event_options_t &options, runtime_event_callback_t callback, void *userData)
{
    if (!this->m_taskManager->isMainThread())
    {
        return false;
    }
    FEventSubscription *target = this->findSubscription(options.clientId, options.eventId);
    if (target == NULL)
    {
        return false;
    }

    envelope_t envelope = {};
    envelope.type = ENVELOPE_MESSAGE_EVENT;
    envelope.ctrl = ENVELOPE_CTRL_EXPECT_REPLY;
    envelope.seq = this->m_taskManager->nextId();
    envelope.id = target->envelope.id;
    envelope.flag = target->envelope.flag;
    envelope.payload = options.payload;
    envelope.payloadLen = options.payloadLen;
    return this->m_taskManager->sendAsync(target->clientId, envelope, callback, userData);
}

/** 同步触发指定事件订阅并在主线程等待回复 */
bool FTaskEventService::syncEmit(const runtime_event_options_t &options, envelope_t **outReply)
{
    if (outReply != NULL)
    {
        *outReply = NULL;
    }
    if (!this->m_taskManager->isMainThread())
    {
        return false;
    }
    FEventSubscription *target = this->findSubscription(options.clientId, options.eventId);
    if (target == NULL)
    {
        return false;
    }

    envelope_t envelope = {};
    envelope.type = ENVELOPE_MESSAGE_EVENT;
    envelope.ctrl = ENVELOPE_CTRL_EXPECT_REPLY;
    envelope.seq = this->m_taskManager->nextId();
    envelope.id = target->envelope.id;
    envelope.flag = target->envelope.flag;
    envelope.payload = options.payload;
    envelope.payloadLen = options.payloadLen;
    return this->m_taskManager->sendSync(target->clientId, envelope, outReply);
}
} // namespace runtime
