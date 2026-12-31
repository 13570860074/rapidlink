#include "shared-memory-transport.h"

#define NANOTIME_IMPLEMENTATION
#include "nanotime.h"
#include "protocol/wire-frame.h"

#include <algorithm>
#include <thread>

SharedMemoryTransport::SharedMemoryTransport() : m_client(createSharedMemoryClient()) {}

SharedMemoryTransport::~SharedMemoryTransport()
{
    this->close();
}

bool SharedMemoryTransport::open(const std::string &channelName, uint32_t envelopeVersion)
{
    if (this->m_client == nullptr || this->m_open.load(std::memory_order_acquire))
    {
        return false;
    }
    const uint32_t headerSize = envelope_header_size(envelopeVersion);
    if (headerSize == 0U || headerSize >= kMaxMessageBytes)
    {
        return false;
    }
    if (!this->m_client->open(channelName))
    {
        return false;
    }
    this->m_headerSize = headerSize;
    this->m_recvBuffer.clear();
    this->m_recvOffset = 0U;
    this->m_cancelled.store(false, std::memory_order_release);
    this->m_open.store(true, std::memory_order_release);
    return true;
}

/** 请求槽被占用时只重试当前分片。每轮检查关闭和取消标志，断连后及时解除阻塞。 */
bool SharedMemoryTransport::sendChunkBlocking(const uint8_t *data, uint32_t len, const uint8_t *payload, uint32_t size)
{
    uint32_t spinCount = 0U;
    while (this->m_open.load(std::memory_order_acquire) && !this->m_cancelled.load(std::memory_order_acquire) &&
           !(this->m_abort && this->m_abort->load(std::memory_order_acquire)))
    {
        if (this->m_client == nullptr || !this->m_client->isOpen())
        {
            return false;
        }
        if (this->m_client->sendBinaryMsg(data, len, payload, size))
        {
            return true;
        }
        /** 活跃消费场景先短促 yield 避免 1ms 睡眠惩罚，持续繁忙再休眠 */
        if (spinCount < kSpinYieldCount)
        {
            ++spinCount;
            std::this_thread::yield();
        }
        else
        {
            nanotime_sleep(kSendRetrySleepNs);
        }
    }
    return false;
}

bool SharedMemoryTransport::send(const uint8_t *data, uint32_t len, const uint8_t *payload, uint32_t size)
{
    if (data == nullptr || len == 0U || len > kMaxMessageBytes || size > kMaxMessageBytes - len || (size && !payload) ||
        this->m_client == nullptr)
    {
        return false;
    }

    /** 无锁小包单槽快路径（send 与 close 均只在主线程执行，槽位空闲时直写无需 m_sendMutex） */
    if (len + size <= kMaxChunkBytes && this->m_open.load(std::memory_order_acquire) &&
        !this->m_cancelled.load(std::memory_order_acquire) &&
        !(this->m_abort && this->m_abort->load(std::memory_order_acquire)) && this->m_client->isOpen() &&
        this->m_client->sendBinaryMsg(data, len, payload, size))
    {
        return true;
    }

    std::lock_guard<std::mutex> lock(this->m_sendMutex);
    if (!this->m_open.load(std::memory_order_acquire) || this->m_cancelled.load(std::memory_order_acquire) ||
        (this->m_abort && this->m_abort->load(std::memory_order_acquire)) || !this->m_client->isOpen())
    {
        return false;
    }

    /** 槽位繁忙或超单槽容量（> 1 MiB）：按单槽上限分片阻塞发送，直至完成或对端断开/取消 */
    if (size)
    {
        // 分段入口的 data 为固定包头。首槽写入包头和尽可能多的载荷，后续槽仅写载荷。
        if (len > kMaxChunkBytes)
            return false;
        const uint32_t first = std::min(size, kMaxChunkBytes - len);
        if (!sendChunkBlocking(data, len, payload, first))
            return false;
        data = payload + first;
        len = size - first;
    }
    uint32_t offset = 0U;
    while (offset < len)
    {
        const uint32_t chunkLen = std::min(kMaxChunkBytes, len - offset);
        if (!this->sendChunkBlocking(data + offset, chunkLen))
        {
            return false;
        }
        offset += chunkLen;
    }
    return true;
}

/** 升级握手阶段直接读取宿主写入的通道名称，尚未进入 Envelope 拆帧流程。 */
bool SharedMemoryTransport::pollRawChunk(std::vector<uint8_t> &chunk)
{
    if (!this->m_open.load(std::memory_order_acquire) || this->m_client == nullptr)
    {
        return false;
    }
    if (!this->m_client->hasReadableData())
    {
        return false;
    }
    const bool result = this->m_client->pollOne(chunk);
    if (!this->m_client->isOpen())
    {
        this->m_open.store(false, std::memory_order_release);
        this->m_cancelled.store(true, std::memory_order_release);
    }
    return result;
}

/** 按当前读偏移取出一帧，半帧保留到下次收到分片后继续拼接。 */
bool SharedMemoryTransport::extractBufferedMessage(std::vector<uint8_t> &message)
{
    const uint32_t headerSize = this->m_headerSize;
    if (headerSize == 0U || headerSize >= kMaxMessageBytes)
    {
        return false;
    }
    const size_t available = this->m_recvBuffer.size() - this->m_recvOffset;
    if (available < sizeof(uint32_t))
    {
        return false;
    }

    const uint8_t *header = this->m_recvBuffer.data() + this->m_recvOffset;
    uint32_t frameLen = 0U;
    if (!rapidlink::wireFrameLength(header, static_cast<uint32_t>(available), headerSize, frameLen))
    {
        /** 版本不符或包头超长：仅标记断开并唤醒监听线程，由上层先 join 再 close 释放映射 */
        this->m_recvBuffer.clear();
        this->m_recvOffset = 0U;
        this->m_cancelled.store(true, std::memory_order_release);
        this->m_open.store(false, std::memory_order_release);
        this->wakeReplyWaiter();
        return false;
    }

    if (frameLen == 0U || available < frameLen)
    {
        return false;
    }

    message.assign(header, header + frameLen);
    this->m_recvOffset += frameLen;
    if (this->m_recvOffset == this->m_recvBuffer.size())
    {
        this->m_recvBuffer.clear();
        this->m_recvOffset = 0U;
    }
    else if (this->m_recvOffset >= 64U * 1024U)
    {
        /** 延迟压缩已消费前缀，摊薄 memmove 开销 */
        this->m_recvBuffer.erase(this->m_recvBuffer.begin(),
                                 this->m_recvBuffer.begin() + static_cast<ptrdiff_t>(this->m_recvOffset));
        this->m_recvOffset = 0U;
    }
    return true;
}

/** 单次最多交付一帧。先处理累积区，再尝试从共享槽直接交给同步等待者。 */
SharedMemoryTransport::PollResult SharedMemoryTransport::pollOne(std::vector<uint8_t> &message,
                                                                 DirectConsumeFn tryDirect, void *userData)
{
    if (!this->m_open.load(std::memory_order_acquire) || this->m_client == nullptr)
    {
        return PollResult::Empty;
    }
    const uint32_t headerSize = this->m_headerSize;
    if (headerSize == 0U || headerSize >= kMaxMessageBytes)
    {
        return PollResult::Empty;
    }

    /** 先消费上次粘包残留的完整消息 */
    if (this->m_recvOffset < this->m_recvBuffer.size() && this->extractBufferedMessage(message))
    {
        if (tryDirect != nullptr && tryDirect(userData, message.data(), static_cast<uint32_t>(message.size())))
        {
            return PollResult::DirectConsumed;
        }
        return PollResult::MessageReady;
    }

    /** 无可读回复槽时无锁快返 */
    while (this->m_open.load(std::memory_order_acquire))
    {
        const uint8_t *slotData = nullptr;
        uint32_t slotLen = 0U;
        if (!this->m_client->peekReplySlot(slotData, slotLen))
        {
            if (!this->m_client->isOpen())
            {
                this->m_open.store(false, std::memory_order_release);
                this->m_cancelled.store(true, std::memory_order_release);
            }
            return PollResult::Empty;
        }

        /** 快路径：缓存为空且当前槽位恰好是一条完整消息 */
        if (this->m_recvBuffer.empty() && slotLen >= headerSize)
        {
            uint32_t frameLen = 0U;
            if (rapidlink::wireFrameLength(slotData, slotLen, headerSize, frameLen) && frameLen == slotLen)
            {
                /** 优先直接拷贝至调用方同步等待缓冲区（1 次 memcpy 零中间拷贝），随后立刻归还槽位 */
                if (tryDirect != nullptr && tryDirect(userData, slotData, slotLen))
                {
                    this->m_client->releaseReplySlot();
                    return PollResult::DirectConsumed;
                }
                message.assign(slotData, slotData + slotLen);
                this->m_client->releaseReplySlot();
                return PollResult::MessageReady;
            }
        }

        /** 慢路径：追加到流式累计缓存，归还槽位后再尝试还原完整消息（兼容 > 1 MiB 跨槽位分片） */
        this->m_recvBuffer.insert(this->m_recvBuffer.end(), slotData, slotData + slotLen);
        this->m_client->releaseReplySlot();
        if (this->extractBufferedMessage(message))
        {
            if (tryDirect != nullptr && tryDirect(userData, message.data(), static_cast<uint32_t>(message.size())))
            {
                return PollResult::DirectConsumed;
            }
            return PollResult::MessageReady;
        }
    }
    return PollResult::Empty;
}

bool SharedMemoryTransport::hasReadableSlot() const
{
    if (!this->m_open.load(std::memory_order_acquire) || this->m_client == nullptr)
    {
        return false;
    }
    return this->m_client->hasReadableData();
}

/** 设置客户端等待回复的标志，宿主据此决定发布数据后是否需要系统唤醒。 */
void SharedMemoryTransport::setReplyWaiting(bool waiting)
{
    if (this->m_client != nullptr)
    {
        this->m_client->setReplyWaiting(waiting);
    }
}

bool SharedMemoryTransport::waitForReply()
{
    return this->m_client != nullptr && this->m_client->waitForReply();
}

void SharedMemoryTransport::wakeReplyWaiter()
{
    if (this->m_client != nullptr)
    {
        this->m_client->wakeReplyWaiter();
    }
}

bool SharedMemoryTransport::isOpen() const
{
    return this->m_open.load(std::memory_order_acquire);
}

/** 请求终止忙槽等待，底层映射仍由关闭流程回收。 */
void SharedMemoryTransport::cancelSends()
{
    this->m_cancelled.store(true, std::memory_order_release);
}

void SharedMemoryTransport::close()
{
    /** 先原子置位唤醒阻塞中的 send()，再加锁释放底层映射 */
    this->m_cancelled.store(true, std::memory_order_release);
    this->m_open.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(this->m_sendMutex);
    if (this->m_client != nullptr)
    {
        this->m_client->close();
    }
}
