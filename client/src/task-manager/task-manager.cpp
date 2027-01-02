#include "task-manager.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"
#include "event-manager/event-manager.h"
#include "nanotime.h"
#include "protocol/wire-limits.h"
#include "sync-limits.h"
#include "task/spin-pause.h"
#include "system-manager/system-manager.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

namespace
{
    /** 同步等待期间单次共享内存轮询最大批处理帧数 */
    constexpr size_t kWaitPollBatchSize = 256U;

    /** 将任务安全投递到初始化主线程事件循环 */
    inline void postToMainThread(ThreadDispatchService::Callback cb, void *userData)
    {
        if (Application *app = Application::instance())
        {
            if (app->systemManager() != nullptr && app->systemManager()->threadDispatchService() != nullptr)
            {
                app->systemManager()->threadDispatchService()->post(cb, userData);
            }
        }
    }

    /** 同步请求发包前关闭客户端休眠门控、退出后恢复（保证热路径零 sem_post 且异常/失败也不丢唤醒） */
    struct SyncWaitGateGuard
    {
        ConnectManager *connectManager = nullptr;
        TaskManager::AliveRef alive;
        SyncWaitGateGuard(bool active, TaskManager::AliveFlag *lifetime) : alive(lifetime)
        {
            if (active)
            {
                if (Application *app = Application::instance())
                {
                    this->connectManager = app->connectManager();
                    if (this->connectManager != nullptr)
                    {
                        this->connectManager->beginSyncWait();
                    }
                }
            }
        }
        ~SyncWaitGateGuard()
        {
            /** 同步回调可以销毁整个客户端，此时连接管理器也已释放。 */
            if (*alive && this->connectManager != nullptr)
            {
                this->connectManager->endSyncWait();
            }
        }
    };
} // namespace

/** 先标记对象已销毁，再终止仍在栈上的等待。回调返回后各层通过共享存活标志判断能否继续访问管理器。 */
TaskManager::~TaskManager()
{
    for (auto *wait = m_syncCalls.top(); wait; wait = wait->parent)
    {
        wait->ok = false;
        wait->done = true;
    }
    if (this->m_alive != nullptr)
    {
        this->m_alive->alive = false;
        if (--this->m_alive->refs == 0U)
        {
            delete this->m_alive;
        }
        this->m_alive = nullptr;
    }
}

/** 追加跨线程连接事件，返回队列此前是否为空，方便调用方合并主线程唤醒。 */
bool TaskManager::enqueue(PendingEvent event)
{
    std::lock_guard<std::mutex> lock(this->m_queueMutex);
    const bool first = this->m_pendingEvents.empty();
    this->m_pendingEvents.push_back(std::move(event));
    this->m_hasPending.store(true, std::memory_order_release);
    return first;
}

void TaskManager::onPlatformTaskDispatch(void *userData)
{
    static_cast<TaskManager *>(userData)->implement();
}

void TaskManager::onHostOpenEvent(void *userData, uint32_t clientId, uint32_t envelopeVersion, bool syncFlag)
{
    TaskManager *self = static_cast<TaskManager *>(userData);
    if (clientId == 0U)
    {
        return;
    }
    self->enqueue({kHostOpen, clientId, {envelopeVersion, syncFlag}, {}});
    /** 主线程投递会合并，绑定层以 kHostOpen 实际处理完成为准。 */
    postToMainThread(&TaskManager::onPlatformTaskDispatch, self);
}

void TaskManager::onHostCloseEvent(void *userData, uint32_t clientId)
{
    TaskManager *self = static_cast<TaskManager *>(userData);
    if (self->enqueue({kHostClose, clientId, {}, {}}) && !self->isWaitingSync())
    {
        postToMainThread(&TaskManager::onPlatformTaskDispatch, self);
    }
}

/** 优先复制到调用方的预分配区，容量不足时将完整帧存入备用容器。 */
void TaskManager::deliverSyncReply(FSyncWait *wait, const envelope_t &header, const uint8_t *data, uint32_t len)
{
    if (wait->payloadOnly)
    {
        const uint32_t pLen = header.payloadLen;
        wait->replyCtrl = header.ctrl;
        wait->replyFlag = header.flag;
        wait->outLen = pLen;
        const bool sameEpoch = (wait->jsEpochPtr == nullptr || *wait->jsEpochPtr == wait->jsEpochStart);
        if (wait->hasDest && sameEpoch && pLen <= wait->destCap)
        {
            if (pLen > 0U && header.payload != nullptr)
            {
                std::memcpy(wait->destBuf, header.payload, pLen);
            }
            wait->where = 0U;
        }
        else if (wait->outBuf != nullptr && pLen <= wait->outCap)
        {
            if (pLen > 0U && header.payload != nullptr)
            {
                std::memcpy(wait->outBuf, header.payload, pLen);
            }
            wait->where = 1U;
        }
        else if (wait->rawReply != nullptr)
        {
            if (pLen > 0U && header.payload != nullptr)
            {
                wait->rawReply->assign(header.payload, header.payload + pLen);
            }
            else
            {
                wait->rawReply->clear();
            }
            wait->where = 2U;
        }
        wait->ok = true;
        wait->done = true;
        return;
    }
    if (wait->outBuf != nullptr && len <= wait->outCap)
    {
        if (len > 0U)
        {
            std::memcpy(wait->outBuf, data, len);
        }
        wait->outLen = len;
    }
    else if (wait->rawReply != nullptr)
    {
        wait->rawReply->assign(data, data + len);
        wait->outLen = len;
    }
    wait->ok = true;
    wait->done = true;
}

/** 只让版本匹配的同步回复走直达路径。其他业务帧仍须回到正常派发流程。 */
bool TaskManager::tryConsumeDirectMessage(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len)
{
    TaskManager *self = static_cast<TaskManager *>(userData);
    /** 队列中有更早的后台事件时退回常规路径，严格保持 FIFO 顺序 */
    if (self->m_hasPending.load(std::memory_order_acquire) || !self->m_syncCalls.active())
    {
        return false;
    }
    envelope_t header = {};
    if (envelope_decode(data, len, &header) != ENVELOPE_TRUE || header.type != ENVELOPE_MESSAGE_RESPONSE ||
        header.version != self->wireOptions(clientId).version)
    {
        return false;
    }
    return self->consumeSyncReply(clientId, header, data, len);
}

/** 按连接、ID 和序号找到对应层。外层回复可提前就绪，函数返回顺序仍由调用栈决定。 */
bool TaskManager::consumeSyncReply(uint32_t clientId, const envelope_t &header, const uint8_t *data, uint32_t len)
{
    auto *wait = static_cast<FSyncWait *>(m_syncCalls.find(clientId, header.id, header.seq));
    if (!wait || wait->done)
    {
        return false;
    }
    deliverSyncReply(wait, header, data, len);
    return true;
}

/** 只结束匹配连接的等待。taskId 为 0 用于断连，seq 为 0 用于整项取消。 */
bool TaskManager::cancelSyncWaits(uint32_t clientId, uint64_t taskId, uint64_t seq)
{
    return m_syncCalls.cancel(clientId, taskId, seq);
}

void TaskManager::onHostMessageEvent(void *userData, uint32_t clientId, const uint8_t *data, uint32_t len)
{
    TaskManager *self = static_cast<TaskManager *>(userData);
    envelope_t envelope = {};
    if (envelope_decode(data, len, &envelope) != ENVELOPE_TRUE)
    {
        return;
    }

    /** poll() 返回后再派发，保证回调内可重入 sendSync。 */
    if (!self->enqueue({kHostMessage, clientId, {}, {data, data + len}}) || self->isWaitingSync())
    {
        return;
    }
    if (self->isMainThread())
    {
        /** 加速通道本轮 poll 后会主动调用 flushPending。 */
        ConnectManager *connect = Application::instance()->connectManager();
        if (connect != nullptr && connect->isFastChannelDispatching())
        {
            return;
        }
    }
    postToMainThread(&TaskManager::onPlatformTaskDispatch, self);
}

void TaskManager::flushPending()
{
    if (this->m_hasPending.load(std::memory_order_acquire) && this->isMainThread())
    {
        this->implement();
    }
}

void TaskManager::onInit()
{
    this->m_initThreadId = std::this_thread::get_id();
    EventManager *eventManager = Application::instance()->eventManager();
    eventManager->on(EEventType::kHostBridge_Open, reinterpret_cast<void *>(&TaskManager::onHostOpenEvent), this);
    eventManager->on(EEventType::kHostBridge_Close, reinterpret_cast<void *>(&TaskManager::onHostCloseEvent), this);
    eventManager->on(EEventType::kHostBridge_RecvMsg, reinterpret_cast<void *>(&TaskManager::onHostMessageEvent), this);
}

void TaskManager::setCallbacks(const FTaskCallbacks &callbacks)
{
    this->m_callbacks = callbacks;
}
bool TaskManager::isMainThread() const
{
    return std::this_thread::get_id() == this->m_initThreadId;
}

/** 缓存最近访问的宿主握手结果，切换连接时按 clientId 重查版本和同步能力。 */
TaskManager::WireOptions TaskManager::wireOptions(uint32_t clientId) const
{
    if (clientId != 0U && clientId == this->m_cachedClientId)
    {
        return this->m_cachedWire;
    }
    const auto client = this->m_hosts.find(clientId);
    if (client == this->m_hosts.end())
    {
        return {};
    }
    this->m_cachedClientId = clientId;
    this->m_cachedWire = client->second;
    return this->m_cachedWire;
}

/** 在主线程逐项交付后台事件，进入业务代码前就释放队列锁。 */
void TaskManager::implement()
{
    const AliveRef alive(this->m_alive);
    while (*alive && this->m_hasPending.load(std::memory_order_acquire))
    {
        /** 回调可再次 sendSync。只取当前事件，确保内层能看到所有已到达的帧。 */
        PendingEvent event;
        {
            std::lock_guard<std::mutex> lock(this->m_queueMutex);
            event = std::move(this->m_pendingEvents.front());
            this->m_pendingEvents.pop_front();
            this->m_hasPending.store(!this->m_pendingEvents.empty(), std::memory_order_release);
        }
        const uint32_t clientId = event.clientId;
        switch (event.type)
        {
        case ETaskEventType::kHostOpen:
            this->m_hosts[clientId] = event.wire;
            this->m_cachedClientId = clientId;
            this->m_cachedWire = event.wire;
            if (this->m_callbacks.onHostRegistered != nullptr)
            {
                this->m_callbacks.onHostRegistered(this->m_callbacks.userData);
            }
            break;
        case ETaskEventType::kHostClose:
            this->m_hosts.erase(clientId);
            if (this->m_cachedClientId == clientId)
            {
                this->m_cachedClientId = 0U;
                this->m_cachedWire = {};
            }
            this->cancelSyncWaits(clientId);
            if (this->m_callbacks.onClose != nullptr)
            {
                this->m_callbacks.onClose(this->m_callbacks.userData, clientId);
            }
            break;
        case ETaskEventType::kHostMessage:
            this->handleMessage(clientId, event.raw.data(), static_cast<uint32_t>(event.raw.size()));
            break;
        }
    }
}

/** 原生层优先处理同步等待的终态，其余帧交给脚本层匹配异步等待或派发业务。 */
void TaskManager::handleMessage(uint32_t clientId, const uint8_t *data, uint32_t len)
{
    envelope_t header = {};
    if (envelope_decode(data, len, &header) != ENVELOPE_TRUE || header.version != this->wireOptions(clientId).version)
    {
        return;
    }

    if (header.type == ENVELOPE_MESSAGE_RESPONSE && this->consumeSyncReply(clientId, header, data, len))
    {
        return;
    }
    if (header.type == ENVELOPE_MESSAGE_CANCEL)
    {
        /** 整流取消还要交给脚本层清理同一 ID 下的异步等待。 */
        const bool matched = this->cancelSyncWaits(clientId, header.id, header.seq);
        if (matched && header.seq != 0)
        {
            return;
        }
    }

    if (this->m_callbacks.onMessage != nullptr)
    {
        this->m_callbacks.onMessage(this->m_callbacks.userData, clientId, data, len);
    }
}

/** 等待期间继续处理连接事件和快通道回复。任何回调都有可能销毁客户端。 */
bool TaskManager::sync(FSyncWait &wait)
{
    const AliveRef alive(this->m_alive);
    this->m_waitDepth.fetch_add(1U);
    /** 此时已发出请求，重入发送可安全复用请求缓冲区。 */
    if (this->m_callbacks.onSyncEnter != nullptr)
    {
        this->m_callbacks.onSyncEnter(this->m_callbacks.userData);
        if (!*alive)
        {
            return false;
        }
    }

    ConnectManager *connectManager = Application::instance()->connectManager();
    bool hasDeadline = false;
    std::chrono::steady_clock::time_point spinDeadline;
    uint32_t idleSpins = 0U;
    while (wait.done == false)
    {
        if (!*alive)
        {
            return false;
        }
        bool hadQueued = false;
        if (this->m_hasPending.load(std::memory_order_acquire))
        {
            hadQueued = true;
            this->implement();
            if (!*alive)
            {
                return false;
            }
            if (wait.done == true)
            {
                break;
            }
        }
        const size_t polled = connectManager->poll(kWaitPollBatchSize, &TaskManager::tryConsumeDirectMessage, this);
        if (!*alive)
        {
            return false;
        }
        if (wait.done == true)
        {
            break;
        }
        if (hadQueued || polled > 0U)
        {
            idleSpins = 0U;
            hasDeadline = false;
            continue;
        }
        // 每空转 64 次采样一次单调时钟；连续 500us 无活动后退避为 500us 纳秒级休眠
        if ((++idleSpins & 0x3FU) == 0U)
        {
            const auto now = std::chrono::steady_clock::now();
            if (!hasDeadline)
            {
                spinDeadline = now + std::chrono::microseconds(500);
                hasDeadline = true;
            }
            else if (now >= spinDeadline)
            {
                nanotime_sleep(UINT64_C(500000));
                continue;
            }
        }
        rapidlink::spinPause();
    }

    if (!*alive)
    {
        return false;
    }
    this->m_waitDepth.fetch_sub(1U);
    if (this->isWaitingSync() == false && this->m_hasPending.load(std::memory_order_acquire) == true)
    {
        postToMainThread(&TaskManager::onPlatformTaskDispatch, this);
    }
    return wait.ok;
}

/** 按目标连接协商的版本和同步能力发送，普通调用和直接写包头入口共用这条路径。 */
bool TaskManager::sendFrame(uint32_t clientId, const envelope_t &frame, const uint8_t *data, uint32_t len, bool sync)
{
    const auto wire = this->wireOptions(clientId);
    if (wire.version == 0U)
    {
        return false;
    }
    auto *connect = Application::instance()->connectManager();
    // 高层 SDK 已写好标识，直接转发。直接使用原生入口的调用方也无需构造 Sync 位。
    const bool markSync = sync && wire.syncFlag;
    if (frame.version == wire.version && ((frame.ctrl & ENVELOPE_CTRL_SYNC) != 0U) == markSync)
    {
        return connect->sendBinary(clientId, data, len);
    }

    /** 低层调用方可能按本地最高版本编码，不能假定两个版本的包头布局相同。 */
    envelope_t target = frame;
    target.version = wire.version;
    target.ctrl = markSync ? frame.ctrl | ENVELOPE_CTRL_SYNC : frame.ctrl & ~ENVELOPE_CTRL_SYNC;
    uint8_t *encoded = nullptr;
    uint32_t size = 0U;
    if (envelope_encode(&target, encoded, &size) != ENVELOPE_TRUE)
    {
        return false;
    }
    std::unique_ptr<uint8_t[]> packet(encoded);
    return connect->sendBinary(clientId, packet.get(), size);
}

bool TaskManager::send(uint32_t clientId, const uint8_t *data, uint32_t len)
{
    envelope_t header = {};
    if (this->isMainThread() == false || envelope_decode(data, len, &header) != ENVELOPE_TRUE)
    {
        return false;
    }
    if (!this->sendFrame(clientId, header, data, len, false))
    {
        return false;
    }

    if (header.type == ENVELOPE_MESSAGE_CANCEL)
    {
        this->cancelSyncWaits(clientId, header.id, header.seq);
    }
    return true;
}

bool TaskManager::sendSync(uint32_t clientId, const uint8_t *data, uint32_t len, std::vector<uint8_t> &outReply)
{
    return this->sendAndWait(clientId, data, len, nullptr, 0U, outReply) != 0;
}

/** 尝试把完整回复写入 replyBuf。返回负数时从 overflowOut 取出超出容量的帧。 */
int32_t TaskManager::sendSyncInto(uint32_t clientId, const uint8_t *data, uint32_t len, uint8_t *replyBuf,
                                  uint32_t replyCap, std::vector<uint8_t> &overflowOut)
{
    return this->sendAndWait(clientId, data, len, replyBuf, replyCap, overflowOut);
}

/** 对照预登记缓冲区的任务 ID 和协议版本校验帧头，避免等待错误的回复。 */
int32_t TaskManager::sendSyncFast(uint32_t clientId, const uint8_t *data, uint32_t len, uint64_t taskId,
                                  uint32_t frameVersion, uint8_t *replyBuf, uint32_t replyCap,
                                  std::vector<uint8_t> &overflowOut)
{
    if (taskId == 0ULL)
    {
        overflowOut.clear();
        return 0;
    }
    return this->sendAndWait(clientId, data, len, replyBuf, replyCap, overflowOut, taskId, frameVersion);
}

/** 三种同步入口共用等待栈。返回 0 表示失败，正数是写入长度，负数的绝对值是备用容器中的长度。 */
int32_t TaskManager::sendAndWait(uint32_t clientId, const uint8_t *data, uint32_t len, uint8_t *replyBuf,
                                 uint32_t replyCap, std::vector<uint8_t> &overflowOut, uint64_t expectedId,
                                 uint32_t expectedVersion)
{
    overflowOut.clear();
    envelope_t header = {};
    if (!this->isMainThread() || this->m_waitDepth.load(std::memory_order_relaxed) >= rapidlink::kMaxSyncDepth ||
        envelope_decode(data, len, &header) != ENVELOPE_TRUE || (header.ctrl & ENVELOPE_CTRL_EXPECT_REPLY) == 0U ||
        (expectedId && (expectedId != header.id || expectedVersion != header.version)))
    {
        return 0;
    }
    SyncWaitGateGuard syncGate(!this->isWaitingSync(), this->m_alive);
    FSyncWait wait = {};
    wait.outBuf = replyBuf;
    wait.outCap = replyCap;
    wait.rawReply = &overflowOut;
    const AliveRef alive(m_alive);
    m_syncCalls.push(wait, clientId, header, 0);
    const bool ok = sendFrame(clientId, header, data, len, true) && *alive && sync(wait);
    if (*alive)
    {
        m_syncCalls.pop();
    }
    if (!ok || wait.outLen == 0U)
    {
        return 0;
    }
    if (wait.outLen <= replyCap && overflowOut.empty())
    {
        return static_cast<int32_t>(wait.outLen);
    }
    return -static_cast<int32_t>(wait.outLen);
}

TaskManager::FPayloadSyncResult TaskManager::sendPayloadSync(uint32_t clientId, uint64_t taskId, uint32_t flag,
                                                             uint64_t causalityId, const uint8_t *payload,
                                                             uint32_t payloadLen, uint8_t *replyBuf, uint32_t replyCap,
                                                             bool hasDest, uint8_t *destBuf, uint32_t destCap,
                                                             const uint32_t *jsEpochPtr, uint32_t jsEpochStart,
                                                             std::vector<uint8_t> &overflowOut)
{
    overflowOut.clear();
    if (taskId == 0ULL || !this->isMainThread() ||
        this->m_waitDepth.load(std::memory_order_relaxed) >= rapidlink::kMaxSyncDepth)
    {
        return {};
    }
    const auto wire = this->wireOptions(clientId);
    if (wire.version != ENVELOPE_PROTO_VERSION_V1 ||
        payloadLen > rapidlink::kMaxWireFrameBytes - ENVELOPE_HEADER_SIZE_VERSION1)
    {
        return {};
    }

    envelope_t header = {};
    header.version = wire.version;
    header.type = ENVELOPE_MESSAGE_REQUEST;
    header.ctrl = static_cast<envelope_ctrl_t>(wire.syncFlag ? (ENVELOPE_CTRL_EXPECT_REPLY | ENVELOPE_CTRL_SYNC)
                                                             : ENVELOPE_CTRL_EXPECT_REPLY);
    header.id = taskId;
    header.seq = 0ULL;
    header.causalityId = causalityId;
    header.reserved = 0ULL;
    header.flag = flag;
    header.payloadLen = payloadLen;
    header.payload = payloadLen > 0U ? payload : nullptr;

    uint8_t headerBytes[ENVELOPE_HEADER_SIZE_VERSION1];
    if (envelope_encode_header(&header, headerBytes, static_cast<uint32_t>(sizeof(headerBytes))) == 0U)
    {
        return {};
    }

    SyncWaitGateGuard syncGate(!this->isWaitingSync(), this->m_alive);
    FSyncWait wait = {};
    wait.outBuf = replyBuf;
    wait.outCap = replyCap;
    wait.rawReply = &overflowOut;
    wait.destBuf = destBuf;
    wait.destCap = destCap;
    wait.jsEpochPtr = jsEpochPtr;
    wait.jsEpochStart = jsEpochStart;
    wait.payloadOnly = true;
    wait.hasDest = hasDest;

    const AliveRef alive(this->m_alive);
    this->m_syncCalls.push(wait, clientId, header, 0);
    auto *connect = Application::instance()->connectManager();
    const bool sent = connect->sendBinary(clientId, headerBytes, ENVELOPE_HEADER_SIZE_VERSION1,
                                          payloadLen > 0U ? payload : nullptr, payloadLen);
    const bool ok = sent && *alive && this->sync(wait);
    if (*alive)
    {
        this->m_syncCalls.pop();
    }
    if (!ok || !*alive)
    {
        return {};
    }
    return {static_cast<int32_t>(wait.outLen), wait.replyFlag, wait.replyCtrl, wait.where};
}
