#include "host-fast-channel.h"

#include "application/application.h"
#include "event-manager/event-manager.h"
#include "system-manager/system-manager.h"

#include <algorithm>
#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
#elif defined(__i386__) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace
{
    /** 突发自旋探测时的轻量 CPU 让步提示（与 runtime 侧 cpuPause 对齐） */
    inline void cpuPause()
    {
#if defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__)
        _mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
        __asm__ volatile("yield" ::: "memory");
#else
        std::this_thread::yield();
#endif
    }

    struct DispatchDepthGuard
    {
        uint32_t &depth;
        explicit DispatchDepthGuard(uint32_t &target) : depth(target) { ++this->depth; }
        ~DispatchDepthGuard() { --this->depth; }
    };
} // namespace

HostFastChannel::HostFastChannel(const ConnectionDispatch &dispatch) : m_dispatch(dispatch) {}

HostFastChannel::~HostFastChannel()
{
    this->closeAll();
}

void HostFastChannel::setCallbacks(const Callbacks &callbacks)
{
    this->m_callbacks = callbacks;
}

/** 单连接时直接缓存通道地址，进入多宿主模式后清除缓存，改为按连接查找。 */
void HostFastChannel::refreshSingleChannelCache()
{
    if (this->m_channels.size() == 1U)
    {
        auto it = this->m_channels.begin();
        this->m_singleClientId = it->first;
        this->m_singleChannel = &it->second;
    }
    else
    {
        this->m_singleClientId = 0U;
        this->m_singleChannel = nullptr;
    }
}

/** 开始新一轮升级，先清理同一连接的旧通道并记录本次握手期限。 */
void HostFastChannel::beginOpening(uint32_t clientId, std::chrono::steady_clock::time_point deadline)
{
    this->close(clientId);
    Channel channel;
    channel.state = State::Opening;
    channel.deadline = deadline;
    this->m_channels.emplace(clientId, std::move(channel));
    this->refreshSingleChannelCache();
}

bool HostFastChannel::open(uint32_t clientId, const std::string &channelName, uint32_t envelopeVersion)
{
    auto it = this->m_channels.find(clientId);
    if (it == this->m_channels.end() || it->second.state != State::Opening || channelName.empty())
    {
        return false;
    }
    it->second.channelName = channelName;
    it->second.transport = std::make_unique<SharedMemoryTransport>();
    if (!it->second.transport->open(channelName, envelopeVersion))
    {
        it->second.transport.reset();
        return false;
    }
    auto abortFlag = std::make_shared<std::atomic_bool>(false);
    it->second.sendAbort = abortFlag;
    it->second.transport->setAbortFlag(abortFlag);
    {
        std::lock_guard<std::mutex> lock(this->m_abortMutex);
        this->m_abortFlags[clientId] = std::move(abortFlag);
    }
    const bool armWaiting =
        (this->m_dispatchDepth == 0U) && !this->m_dispatch.isWaitingSync() && this->m_replyWaitingArmed;
    it->second.transport->setReplyWaiting(armWaiting);
    this->startWakeThread(it->second);
    /** 服务端在回复创建通道前已写入握手名称，若槽位已可读则立即调度主线程完成握手 */
    if (it->second.transport->hasReadableSlot())
    {
        this->schedulePoll();
    }
    return true;
}

/** 唤醒线程只安排主线程轮询，业务消息仍由绑定线程派发。 */
void HostFastChannel::schedulePoll()
{
    if (Application *app = Application::instance())
    {
        if (app->systemManager() != nullptr && app->systemManager()->threadDispatchService() != nullptr)
        {
            app->systemManager()->threadDispatchService()->post(&HostFastChannel::onPollDispatch, this);
        }
    }
}

/** 将重新启用回复通知的操作交给下一轮主线程派发，合并连续同步调用间的状态切换。 */
void HostFastChannel::scheduleSyncReArm()
{
    if (Application *app = Application::instance())
    {
        if (app->systemManager() != nullptr && app->systemManager()->threadDispatchService() != nullptr)
        {
            app->systemManager()->threadDispatchService()->post(&HostFastChannel::onSyncReArmDispatch, this);
            return;
        }
    }
    this->m_syncReArmScheduled = false;
    this->m_replyWaitingArmed = true;
    if (this->setChannelsReplyWaiting(true))
    {
        this->schedulePoll();
    }
}

void HostFastChannel::onPollDispatch(void *userData)
{
    HostFastChannel *self = static_cast<HostFastChannel *>(userData);
    if (self != nullptr)
    {
        self->runDispatchLoop();
    }
}

void HostFastChannel::onSyncReArmDispatch(void *userData)
{
    HostFastChannel *self = static_cast<HostFastChannel *>(userData);
    if (self != nullptr)
    {
        self->reArmAfterSyncBurst();
    }
}

/** 恢复通知前复查是否已进入新的同步调用。若挂载时已有回复，直接在主线程处理。 */
void HostFastChannel::reArmAfterSyncBurst()
{
    this->m_syncReArmScheduled = false;
    if (this->m_dispatchDepth > 0U || this->m_dispatch.isWaitingSync() || this->m_replyWaitingArmed)
    {
        return;
    }
    this->m_replyWaitingArmed = true;
    if (this->setChannelsReplyWaiting(true))
    {
        this->runDispatchLoop();
    }
}

/** 先设置每条通道的等待标志，再检查是否已有可读回复，覆盖写入方未发通知的时间窗口。 */
bool HostFastChannel::setChannelsReplyWaiting(bool waiting)
{
    if (this->m_channels.empty())
    {
        return false;
    }
    if (this->m_singleChannel != nullptr)
    {
        auto &transport = this->m_singleChannel->transport;
        if (transport == nullptr || !transport->isOpen())
        {
            return false;
        }
        transport->setReplyWaiting(waiting);
        return waiting && transport->hasReadableSlot();
    }
    bool hasReadable = false;
    for (auto &entry : this->m_channels)
    {
        auto &transport = entry.second.transport;
        if (transport == nullptr || !transport->isOpen())
        {
            continue;
        }
        transport->setReplyWaiting(waiting);
        if (waiting && transport->hasReadableSlot())
        {
            hasReadable = true;
        }
    }
    return hasReadable;
}

/** 同步等待主动轮询回复槽，进入最外层时可暂时关闭空闲唤醒。 */
void HostFastChannel::beginSyncWait()
{
    if (this->m_dispatchDepth == 0U && this->m_replyWaitingArmed)
    {
        this->m_replyWaitingArmed = false;
        this->setChannelsReplyWaiting(false);
    }
}

/** 退出等待后安排一次通知恢复。若外层正在派发，由外层负责重新挂载。 */
void HostFastChannel::endSyncWait()
{
    if (this->m_dispatchDepth == 0U && !this->m_replyWaitingArmed && !this->m_syncReArmScheduled)
    {
        this->m_syncReArmScheduled = true;
        this->scheduleSyncReArm();
    }
}

void HostFastChannel::runDispatchLoop()
{
    if (this->m_channels.empty())
    {
        return;
    }
    if (this->m_dispatchDepth > 0U)
    {
        this->poll(128U);
        return;
    }

    /** flushPending 可能在 JS 回调内销毁整个客户端，保留本轮派发对象直到深度守卫退出。 */
    const auto keepAlive = this->shared_from_this();
    DispatchDepthGuard depthGuard(this->m_dispatchDepth);

    /** 进入活跃态：清零休眠门控位，高频连发期间服务端零系统调用 */
    this->m_replyWaitingArmed = false;
    this->setChannelsReplyWaiting(false);
    const size_t handled = this->poll(128U);
    this->m_dispatch.flushPending();
    if (this->m_channels.empty())
    {
        return;
    }
    if (handled == 0U)
    {
        /** 本轮无业务消息：Dekker 置位休眠门控并复查槽位，防止丢失唤醒 */
        this->m_replyWaitingArmed = true;
        if (!this->setChannelsReplyWaiting(true))
        {
            return;
        }
        this->m_replyWaitingArmed = false;
        this->setChannelsReplyWaiting(false);
        if (this->poll(128U) > 0U)
        {
            this->m_dispatch.flushPending();
        }
    }

    /**
     * 突发续期探测循环（与 rapidlink::FHostFastChannel::onPollDispatch 对称）：
     * 1. 在 kBurstContinueWindowUs 窗口内细粒度自旋探测，连续到来的事件在主线程原地热消费；
     * 2. 窗口到期前先置位 replyWaiting = 1 并复查槽位，无漏网消息再交还 libuv 进入 0% CPU 休眠。
     */
    const auto window = std::chrono::microseconds(kBurstContinueWindowUs);
    while (!this->m_channels.empty())
    {
        auto deadline = std::chrono::steady_clock::now() + window;
        uint32_t idleSpins = 0U;
        uint32_t busyCount = 0U;
        bool deadlineDirty = false;
        while (!this->m_channels.empty())
        {
            if (this->poll(128U) > 0U)
            {
                this->m_dispatch.flushPending();
                idleSpins = 0U;
                deadlineDirty = true;
                if ((++busyCount & 0x1FU) == 0U)
                {
                    deadline = std::chrono::steady_clock::now() + window;
                    deadlineDirty = false;
                }
                continue;
            }
            cpuPause();
            if ((++idleSpins & 0x0FU) == 0U)
            {
                const auto now = std::chrono::steady_clock::now();
                if (deadlineDirty)
                {
                    deadline = now + window;
                    deadlineDirty = false;
                }
                else if (now >= deadline)
                {
                    break;
                }
            }
        }

        this->m_replyWaitingArmed = true;
        if (!this->setChannelsReplyWaiting(true))
        {
            break;
        }
        this->m_replyWaitingArmed = false;
        this->setChannelsReplyWaiting(false);
    }
}

/** 唤醒线程等待系统通知并向主线程投递工作，不在此线程调用 JS。 */
void HostFastChannel::startWakeThread(Channel &channel)
{
    this->stopWakeThread(channel);
    SharedMemoryTransport *transport = channel.transport.get();
    if (transport == nullptr)
    {
        return;
    }
    channel.stopWake = std::make_unique<std::atomic_bool>(false);
    std::atomic_bool *stopFlag = channel.stopWake.get();
    /** 跨进程唤醒线程仅阻塞等待内核信号量/Event，门控位统一由主线程维护，杜绝盲睡与竞态 */
    channel.wakeThread = std::thread([this, transport, stopFlag]() {
        while (!stopFlag->load(std::memory_order_acquire) && transport->isOpen() && transport->waitForReply())
        {
            if (stopFlag->load(std::memory_order_acquire) || !transport->isOpen())
            {
                break;
            }
            if (!this->m_dispatch.isWaitingSync())
            {
                this->schedulePoll();
            }
        }
    });
}

void HostFastChannel::stopWakeThread(Channel &channel)
{
    if (channel.stopWake != nullptr)
    {
        channel.stopWake->store(true, std::memory_order_release);
    }
    if (channel.transport != nullptr)
    {
        channel.transport->setReplyWaiting(false);
        channel.transport->wakeReplyWaiter();
    }
    if (channel.wakeThread.joinable())
    {
        channel.wakeThread.join();
    }
    channel.stopWake.reset();
}

bool HostFastChannel::isOpening(uint32_t clientId) const
{
    const auto it = this->m_channels.find(clientId);
    return it != this->m_channels.end() && it->second.state == State::Opening;
}

void HostFastChannel::abortSends(uint32_t clientId)
{
    std::shared_ptr<std::atomic_bool> flag;
    {
        std::lock_guard<std::mutex> lock(this->m_abortMutex);
        auto it = this->m_abortFlags.find(clientId);
        if (it != this->m_abortFlags.end())
        {
            flag = it->second;
        }
    }
    if (flag != nullptr)
    {
        flag->store(true, std::memory_order_release);
    }
}

void HostFastChannel::close(uint32_t clientId)
{
    {
        std::lock_guard<std::mutex> lock(this->m_abortMutex);
        this->m_abortFlags.erase(clientId);
    }
    auto it = this->m_channels.find(clientId);
    if (it == this->m_channels.end())
    {
        return;
    }
    this->stopWakeThread(it->second);
    if (it->second.transport != nullptr)
    {
        it->second.transport->close();
    }
    this->m_channels.erase(it);
    this->refreshSingleChannelCache();
}

void HostFastChannel::closeAll()
{
    {
        std::lock_guard<std::mutex> lock(this->m_abortMutex);
        this->m_abortFlags.clear();
    }
    for (auto &entry : this->m_channels)
    {
        this->stopWakeThread(entry.second);
        if (entry.second.transport != nullptr)
        {
            entry.second.transport->close();
        }
    }
    this->m_channels.clear();
    this->refreshSingleChannelCache();
    this->m_receivedPacket.clear();
    this->m_replyWaitingArmed = true;
    this->m_syncReArmScheduled = false;
}

/** 区分通道未启用、已发送和发送失败，调用方据此决定能否走 WebSocket。 */
HostFastChannel::SendResult HostFastChannel::trySend(uint32_t clientId, const uint8_t *data, uint32_t len,
                                                     const uint8_t *payload, uint32_t size)
{
    Channel *channel = nullptr;
    if (this->m_singleChannel != nullptr && this->m_singleClientId == clientId)
    {
        channel = this->m_singleChannel;
    }
    else
    {
        auto it = this->m_channels.find(clientId);
        if (it == this->m_channels.end())
        {
            return SendResult::Inactive;
        }
        channel = &it->second;
    }
    if (channel->state == State::Opening)
    {
        /** 升级握手期间暂不接受业务消息 */
        return SendResult::Failed;
    }
    if (channel->transport == nullptr || !channel->transport->isOpen())
    {
        return SendResult::Failed;
    }
    return channel->transport->send(data, len, payload, size) ? SendResult::Sent : SendResult::Failed;
}

size_t HostFastChannel::poll(size_t maxEvents, DirectMessageFn tryDirect, void *userData)
{
    if (this->m_channels.empty() || maxEvents == 0U)
    {
        return 0U;
    }

    /** 单连接直接轮询缓存的通道，省去构造连接快照和查表的开销。 */
    if (this->m_singleChannel != nullptr)
    {
        const uint32_t clientId = this->m_singleClientId;
        size_t handled = 0U;
        if (this->m_singleChannel->state == State::Opening)
        {
            this->pollOpening(clientId, *this->m_singleChannel);
        }
        else
        {
            this->pollActive(clientId, handled, maxEvents, tryDirect, userData);
        }
        return handled;
    }

    /** 多通道场景：复用 m_pollClientIds 缓冲避免每轮自旋堆分配 */
    this->m_pollClientIds.clear();
    this->m_pollClientIds.reserve(this->m_channels.size());
    for (const auto &entry : this->m_channels)
    {
        this->m_pollClientIds.push_back(entry.first);
    }

    size_t handled = 0U;
    for (size_t i = 0U; i < this->m_pollClientIds.size() && handled < maxEvents; ++i)
    {
        const uint32_t clientId = this->m_pollClientIds[i];
        auto it = this->m_channels.find(clientId);
        if (it == this->m_channels.end())
        {
            continue;
        }
        if (it->second.state == State::Opening)
        {
            this->pollOpening(clientId, it->second);
        }
        else
        {
            this->pollActive(clientId, handled, maxEvents, tryDirect, userData);
        }
    }
    return handled;
}

/** 校验宿主预写入的通道名称。超时、映射失效或名称不符时通知连接层回退。 */
void HostFastChannel::pollOpening(uint32_t clientId, Channel &channel)
{
    auto notifyFallback = [this, clientId]() {
        this->close(clientId);
        if (this->m_callbacks.onFallback != nullptr)
        {
            this->m_callbacks.onFallback(this->m_callbacks.userData, clientId);
        }
    };

    /** 尚未收到服务端回复（transport 还未创建），仅检查升级超时 */
    if (channel.transport == nullptr)
    {
        if (std::chrono::steady_clock::now() >= channel.deadline)
        {
            notifyFallback();
        }
        return;
    }

    if (!channel.transport->isOpen())
    {
        notifyFallback();
        return;
    }

    /** 读取服务端写入的原始通道名称进行握手核对 */
    std::vector<uint8_t> handshake;
    if (channel.transport->pollRawChunk(handshake))
    {
        const bool matches = handshake.size() == channel.channelName.size() &&
                             std::equal(handshake.begin(), handshake.end(), channel.channelName.begin());
        if (!matches)
        {
            notifyFallback();
            return;
        }
        channel.state = State::Active;
        if (this->m_callbacks.onReady != nullptr)
        {
            this->m_callbacks.onReady(this->m_callbacks.userData, clientId);
        }
        return;
    }

    if (!channel.transport->isOpen() || std::chrono::steady_clock::now() >= channel.deadline)
    {
        notifyFallback();
    }
}

/** 优先尝试将匹配的同步回复交给等待层，其他完整帧按普通消息路径派发。 */
void HostFastChannel::pollActive(uint32_t clientId, size_t &handled, size_t maxEvents, DirectMessageFn tryDirect,
                                 void *userData)
{
    struct DirectContext
    {
        DirectMessageFn fn;
        void *userData;
        uint32_t clientId;
    };
    DirectContext directCtx = {tryDirect, userData, clientId};
    const SharedMemoryTransport::DirectConsumeFn directHost =
        tryDirect != nullptr
            ? SharedMemoryTransport::DirectConsumeFn([](void *ctxPtr, const uint8_t *data, uint32_t len) -> bool {
                  auto *ctx = static_cast<DirectContext *>(ctxPtr);
                  return ctx->fn(ctx->userData, ctx->clientId, data, len);
              })
            : SharedMemoryTransport::DirectConsumeFn(nullptr);

    EventManager *eventManager = Application::instance()->eventManager();
    while (handled < maxEvents)
    {
        Channel *channel = nullptr;
        if (this->m_singleChannel != nullptr && this->m_singleClientId == clientId)
        {
            channel = this->m_singleChannel;
        }
        else
        {
            auto it = this->m_channels.find(clientId);
            if (it == this->m_channels.end())
            {
                break;
            }
            channel = &it->second;
        }
        if (channel->state != State::Active)
        {
            break;
        }
        auto &transport = channel->transport;
        if (transport != nullptr)
        {
            const auto result = transport->pollOne(this->m_receivedPacket, directHost, &directCtx);
            if (result == SharedMemoryTransport::PollResult::DirectConsumed)
            {
                ++handled;
                /** 同步直通消费命中后立刻返回，避免对空槽再做无意义的二次探查 */
                return;
            }
            if (result == SharedMemoryTransport::PollResult::MessageReady)
            {
                ++handled;
                if (eventManager != nullptr)
                {
                    eventManager->_emit(EEventType::kHostBridge_RecvMsg, clientId,
                                        static_cast<const uint8_t *>(this->m_receivedPacket.data()),
                                        static_cast<uint32_t>(this->m_receivedPacket.size()));
                }
                continue;
            }
        }

        /** 映射失效，通知连接服务结束已绑定的会话 */
        if (transport == nullptr || !transport->isOpen())
        {
            this->close(clientId);
            if (this->m_callbacks.onFallback != nullptr)
            {
                this->m_callbacks.onFallback(this->m_callbacks.userData, clientId);
            }
        }
        break;
    }
}
