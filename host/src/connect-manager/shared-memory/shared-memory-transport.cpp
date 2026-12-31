#include "shared-memory-transport.h"
#ifndef __EMSCRIPTEN__
#include "nanotime.h"
#endif

#include <algorithm>
#include <thread>

namespace rapidlink
{

    FSharedMemoryTransport::FSharedMemoryTransport(std::unique_ptr<FSharedMemoryServer> server)
        : m_server(std::move(server))
    {
    }

    FSharedMemoryTransport::~FSharedMemoryTransport()
    {
        this->close();
    }

    bool FSharedMemoryTransport::listen(uint32_t clientId, uint32_t envelopeVersion)
    {
        std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
        if (this->m_server == nullptr || this->m_open.load(std::memory_order_acquire))
        {
            return false;
        }
        if (!this->m_server->setEnvelopeVersion(envelopeVersion))
        {
            return false;
        }
        if (!this->m_server->listen(clientId))
        {
            return false;
        }
        this->clearPendingLocked();
        this->m_cancelled.store(false, std::memory_order_release);
        this->m_open.store(true, std::memory_order_release);
        return true;
    }

    /** 正常轮询时直接转交入站帧。在阻塞发送中代收的帧必须复制，稍后再进入业务代码。 */
    void FSharedMemoryTransport::onServerRecv(void *userData, const uint8_t *data, uint32_t len)
    {
        FSharedMemoryTransport *self = static_cast<FSharedMemoryTransport *>(userData);
        if (self == nullptr || data == nullptr || len == 0U)
        {
            return;
        }
        if (self->m_deferRecv)
        {
            self->m_deferredRecv.emplace_back(data, data + len);
            self->m_hasDeferredRecv.store(true, std::memory_order_release);
            return;
        }
        if (self->m_userRecvCallback != nullptr)
        {
            self->m_userRecvCallback(self->m_userRecvUserData, data, len);
        }
    }

    /** 对端也可能在等待请求槽可写。持有发送锁时只腾出请求槽，暂存收到的数据。 */
    void FSharedMemoryTransport::drainIncomingLocked()
    {
        if (this->m_server == nullptr)
        {
            return;
        }
        struct FDeferGuard
        {
            bool &flag;
            bool prev;
            explicit FDeferGuard(bool &target) : flag(target), prev(target) { this->flag = true; }
            ~FDeferGuard() { this->flag = this->prev; }
        } deferGuard(this->m_deferRecv);

        this->m_server->dispatchReadyFrames();
        while (this->m_server != nullptr && this->m_server->poll())
        {
        }
    }

    /** 按原顺序交付阻塞发送期间代收的帧，回调前移出当前项，允许嵌套轮询。 */
    bool FSharedMemoryTransport::deliverDeferred()
    {
        bool delivered = false;
        while (this->m_open.load(std::memory_order_acquire) && !this->m_cancelled.load(std::memory_order_acquire))
        {
            std::vector<uint8_t> message;
            FSharedMemoryServer::FRecvCallback callback = nullptr;
            void *userData = nullptr;
            {
                std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
                if (this->m_deferredRecv.empty())
                {
                    this->m_hasDeferredRecv.store(false, std::memory_order_release);
                    break;
                }
                message = std::move(this->m_deferredRecv.front());
                this->m_deferredRecv.pop_front();
                this->m_hasDeferredRecv.store(!this->m_deferredRecv.empty(), std::memory_order_release);
                callback = this->m_userRecvCallback;
                userData = this->m_userRecvUserData;
            }
            delivered = true;
            if (callback != nullptr && !message.empty())
            {
                callback(userData, message.data(), static_cast<uint32_t>(message.size()));
            }
        }
        return delivered;
    }

    void FSharedMemoryTransport::clearPendingLocked()
    {
        this->m_pendingMessages.clear();
        this->m_hasPending.store(false, std::memory_order_release);
        this->m_deferredRecv.clear();
        this->m_hasDeferredRecv.store(false, std::memory_order_release);
    }

    /** 大帧按序逐片发送。等待对端释放回复槽时继续腾出本端请求槽。 */
    bool FSharedMemoryTransport::sendChunkBlocking(const uint8_t *data, uint32_t len, const uint8_t *tail,
                                                   uint32_t tailLen)
    {
        uint32_t spinCount = 0U;
        while (this->m_open.load(std::memory_order_acquire) && !this->m_cancelled.load(std::memory_order_acquire))
        {
            if (this->m_server == nullptr || !this->m_server->isOpen())
            {
                return false;
            }
            if (this->m_server->sendBinaryParts(data, len, tail, tailLen))
            {
                return true;
            }
            /** 阻塞等待期间仅搬运对端请求槽数据至暂存队列，破除双向写阻塞死锁 */
            this->drainIncomingLocked();
            /** 活跃消费场景先短促 yield 避免 1ms 睡眠惩罚，持续繁忙再休眠降低 CPU 占用 */
            if (spinCount < kSpinYieldCount)
            {
                ++spinCount;
                std::this_thread::yield();
            }
            else
            {
                if (!this->m_server->waitForReplyWritable(1U))
                {
#ifndef __EMSCRIPTEN__
                    nanotime_sleep(kSendRetrySleepNs);
#endif
                }
            }
        }
        return false;
    }

    bool FSharedMemoryTransport::send(const uint8_t *data, uint32_t len)
    {
        return this->sendParts(data, len, nullptr, 0U);
    }

    /** 两段输入分别借用包头和业务载荷。能够立即写完时直接提交，延期发送时由队列保存字节。 */
    bool FSharedMemoryTransport::sendParts(const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen)
    {
        if (head == nullptr || headLen == 0U || (bodyLen > 0U && body == nullptr))
        {
            return false;
        }
        if (headLen > UINT32_MAX - bodyLen)
        {
            return false;
        }
        const uint32_t totalLen = headLen + bodyLen;
        if (totalLen > kMaxWireFrameBytes)
        {
            return false;
        }

        /** 无锁快路径：待发队列为空且单槽可容纳时直写回复槽，跳过 recursive_mutex 开销 */
        if (this->m_server != nullptr && this->m_open.load(std::memory_order_acquire) &&
            !this->m_cancelled.load(std::memory_order_acquire) && !this->m_hasPending.load(std::memory_order_acquire) &&
            totalLen <= this->m_server->maxChunkBytes() && this->m_server->isOpen() &&
            this->m_server->sendBinaryParts(head, headLen, body, bodyLen))
        {
            return true;
        }

        std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
        if (this->m_server == nullptr || !this->m_open.load(std::memory_order_acquire) ||
            this->m_cancelled.load(std::memory_order_acquire) || !this->m_server->isOpen())
        {
            return false;
        }

        /** 单槽可容纳的消息：优先两段直写回复槽，槽位忙时入队等待 poll() 异步刷新（不设上限） */
        const uint32_t chunkLimit = this->m_server->maxChunkBytes();
        if (totalLen <= chunkLimit)
        {
            if (this->m_pendingMessages.empty() && this->m_server->sendBinaryParts(head, headLen, body, bodyLen))
            {
                return true;
            }
            std::vector<uint8_t> queued(totalLen);
            std::memcpy(queued.data(), head, headLen);
            if (bodyLen > 0U)
            {
                std::memcpy(queued.data() + headLen, body, bodyLen);
            }
            this->m_pendingMessages.push_back(std::move(queued));
            this->m_hasPending.store(true, std::memory_order_release);
            /** 同一个忙槽只登记一次。后续入队的消息由队首发送时接续登记。 */
            if (this->m_pendingMessages.size() == 1U)
            {
                this->m_server->notifyWhenReplyWritable();
            }
            return true;
        }

        /** 超过单槽容量（> chunkLimit）：先刷空待发队列保证 FIFO 顺序，再分片阻塞发送直至完成或对端断开 */
        while (!this->m_pendingMessages.empty())
        {
            const auto &packet = this->m_pendingMessages.front();
            if (!this->sendChunkBlocking(packet.data(), static_cast<uint32_t>(packet.size())))
            {
                return false;
            }
            this->m_pendingMessages.pop_front();
            this->m_hasPending.store(!this->m_pendingMessages.empty(), std::memory_order_release);
        }

        // 直接切分两段视图。只有跨越包头和负载边界的分片需要两段写入。
        uint32_t offset = 0U;
        while (offset < totalLen)
        {
            const uint32_t chunkLen = std::min(chunkLimit, totalLen - offset);
            if (offset < headLen)
            {
                const uint32_t fromHead = std::min(chunkLen, headLen - offset);
                if (!this->sendChunkBlocking(head + offset, fromHead, body, chunkLen - fromHead))
                {
                    return false;
                }
            }
            else if (!this->sendChunkBlocking(body + (offset - headLen), chunkLen))
            {
                return false;
            }
            offset += chunkLen;
        }
        return true;
    }

    /** 先尝试推进积压的出站帧，再交付已暂存的入站消息，最后读取新到达的数据。 */
    bool FSharedMemoryTransport::poll()
    {
        if (!this->m_open.load(std::memory_order_acquire) || this->m_server == nullptr)
        {
            return false;
        }

        const bool hasPending = this->m_hasPending.load(std::memory_order_acquire);
        const bool hasDeferred = this->m_hasDeferredRecv.load(std::memory_order_acquire);
        /** 无锁快路径：既无待发消息也无暂存/可读请求槽时直接返回，降低微秒级轮询开销 */
        if (!hasPending && !hasDeferred && !this->m_server->hasReadyFrames() && !this->m_server->hasReadableData())
        {
            return false;
        }

        bool hasActivity = false;
        /** 仅在存在待发队列时才加锁刷新，常态下 poll() 零锁开销 */
        if (hasPending)
        {
            std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
            if (!this->m_open.load(std::memory_order_acquire))
            {
                return false;
            }
            if (this->m_cancelled.load(std::memory_order_acquire))
            {
                this->clearPendingLocked();
            }
            else if (!this->m_pendingMessages.empty())
            {
                const auto &packet = this->m_pendingMessages.front();
                if (this->m_server->sendBinaryParts(packet.data(), static_cast<uint32_t>(packet.size()), nullptr, 0U))
                {
                    this->m_pendingMessages.pop_front();
                    this->m_hasPending.store(!this->m_pendingMessages.empty(), std::memory_order_release);
                    if (!this->m_pendingMessages.empty())
                    {
                        this->m_server->notifyWhenReplyWritable();
                    }
                    hasActivity = true;
                }
            }
        }

        /** 先按 FIFO 派发阻塞发送期间暂存的入站消息，再读底层请求槽 */
        if (this->m_hasDeferredRecv.load(std::memory_order_acquire) && this->deliverDeferred())
        {
            hasActivity = true;
        }
        if (!this->m_open.load(std::memory_order_acquire) || this->m_server == nullptr)
        {
            return hasActivity;
        }

        if (this->m_server->hasReadyFrames())
        {
            this->m_server->dispatchReadyFrames();
            hasActivity = true;
        }
        if (this->m_server->poll())
        {
            hasActivity = true;
        }
        if (!this->m_server->isOpen())
        {
            std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
            this->m_open.store(false, std::memory_order_release);
            this->m_cancelled.store(true, std::memory_order_release);
            this->clearPendingLocked();
        }
        return hasActivity;
    }

    bool FSharedMemoryTransport::isOpen() const
    {
        return this->m_open.load(std::memory_order_acquire);
    }

    bool FSharedMemoryTransport::hasReadableData() const
    {
        return this->m_open.load(std::memory_order_acquire) && this->m_server != nullptr &&
               (this->m_hasDeferredRecv.load(std::memory_order_acquire) || this->m_server->hasReadyFrames() ||
                this->m_server->hasReadableData());
    }

    void FSharedMemoryTransport::setRequestWaiting(bool waiting)
    {
        if (this->m_open.load(std::memory_order_acquire) && this->m_server != nullptr)
        {
            this->m_server->setRequestWaiting(waiting);
        }
    }

    bool FSharedMemoryTransport::waitForRequest()
    {
        if (!this->m_open.load(std::memory_order_acquire) || this->m_server == nullptr)
        {
            return false;
        }
        return this->m_server->waitForRequest() && this->m_open.load(std::memory_order_acquire);
    }

    void FSharedMemoryTransport::wakeRequestWaiter()
    {
        if (this->m_server != nullptr)
        {
            this->m_server->wakeRequestWaiter();
        }
    }

    void FSharedMemoryTransport::cancelSends()
    {
        /** 无锁原子置位唤醒阻塞中的 send()，避免在回调重入 sync() 时与后台断线线程死锁 */
        this->m_cancelled.store(true, std::memory_order_release);
    }

    void FSharedMemoryTransport::close()
    {
        /** 先原子置位唤醒阻塞中的 send()，再加锁释放底层映射 */
        this->m_open.store(false, std::memory_order_release);
        this->m_cancelled.store(true, std::memory_order_release);
        std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
        this->clearPendingLocked();
        if (this->m_server != nullptr)
        {
            this->m_server->close();
        }
    }

    void FSharedMemoryTransport::setRecvCallback(FSharedMemoryServer::FRecvCallback callback, void *userData)
    {
        std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
        this->m_userRecvCallback = callback;
        this->m_userRecvUserData = userData;
        if (this->m_server != nullptr)
        {
            this->m_server->setRecvCallback(&FSharedMemoryTransport::onServerRecv, this);
        }
    }
} // namespace rapidlink
