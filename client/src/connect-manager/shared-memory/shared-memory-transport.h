#ifndef RAPIDLINK_CLIENT_SHARED_MEMORY_TRANSPORT_H
#define RAPIDLINK_CLIENT_SHARED_MEMORY_TRANSPORT_H

#include "protocol/wire-limits.h"
#include "shared-memory-client.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

/**
 * 客户端共享内存传输层（与 runtime 侧 FSharedMemoryTransport 对称）。
 *
 * 职责：
 * 1. 串行化发送并屏蔽底层单槽读写细节；
 * 2. 支持任意大小消息（含 > 1 MiB）：按 1 MiB 分片阻塞发送直至写入或对端断开/取消；
 * 3. 接收方向支持握手原始块读取（pollRawChunk）与 Envelope 流式粘包/分片重组（pollOne）；
 * 4. 支持跨线程立即取消阻塞发送（cancelSends/abort/close）与无锁可读探测（hasReadableData）。
 */
class SharedMemoryTransport
{
  public:
    SharedMemoryTransport();
    ~SharedMemoryTransport();

    SharedMemoryTransport(const SharedMemoryTransport &) = delete;
    SharedMemoryTransport &operator=(const SharedMemoryTransport &) = delete;

    /** 打开 runtime 创建的共享内存映射（传入协商后的 Envelope 协议版本） */
    bool open(const std::string &channelName, uint32_t envelopeVersion = 0U);

    /**
     * 阻塞发送完整消息（兼容 > 1 MiB 分片发送）：
     * 等待槽位空闲并逐片写入，全部写完返回 true；取消、中止或断开返回 false。
     */
    bool send(const uint8_t *data, uint32_t len, const uint8_t *payload = nullptr, uint32_t size = 0);

    /** 非阻塞读取单个原始回复槽（仅用于 Opening 阶段握手名称核对） */
    bool pollRawChunk(std::vector<uint8_t> &chunk);

    /** 单帧直通消费回调（仅允许做同步匹配与单次 memcpy，不得触发 JS 回调或重入 poll） */
    using DirectConsumeFn = bool (*)(void *userData, const uint8_t *data, uint32_t len);

    /** 单次轮询结果 */
    enum class PollResult
    {
        /** 当前无完整消息可读 */
        Empty,
        /** 已通过 tryDirect 零中间拷贝直接消费并归还共享内存槽位 */
        DirectConsumed,
        /** 已将完整消息拷贝到 message 并归还槽位，可安全执行可重入事件派发 */
        MessageReady
    };

    /** 非阻塞读取一条完整 Envelope 业务消息（优先尝试 tryDirect 零中间拷贝消费，未命中则写入 message） */
    PollResult pollOne(std::vector<uint8_t> &message, DirectConsumeFn tryDirect = nullptr, void *userData = nullptr);

    /** 线程安全无锁检查底层回复槽位是否有未消费数据（供后台唤醒线程调用） */
    bool hasReadableSlot() const;

    /** 设置客户端休眠门控位（true = 休眠按需唤醒，false = 活跃态零系统调用） */
    void setReplyWaiting(bool waiting);

    /** 阻塞等待服务端跨进程回复唤醒 */
    bool waitForReply();

    /** 主动唤醒阻塞在 waitForReply() 的线程 */
    void wakeReplyWaiter();

    /** 判断传输通道是否仍可用 */
    bool isOpen() const;

    /** 设置跨线程发送中止标志（WebSocket 断开时由后台线程置位） */
    void setAbortFlag(std::shared_ptr<std::atomic_bool> flag) { this->m_abort = std::move(flag); }

    /** 立即唤醒并中止正在阻塞的发送 */
    void cancelSends();

    /** 关闭映射并唤醒阻塞中的发送者 */
    void close();

  private:
    /** 单槽最大传输字节数（1 MiB） */
    static constexpr uint32_t kMaxChunkBytes = rapidlink::kSharedMemoryChunkBytes;

    /** 接收方向允许重组的最大单条消息字节数（64 MiB） */
    static constexpr uint32_t kMaxMessageBytes = rapidlink::kMaxWireFrameBytes;

    /** 槽位忙时先短促 yield 次数，超出后转为休眠 */
    static constexpr uint32_t kSpinYieldCount = 32U;

    /** 阻塞发送重试休眠间隔（500 微秒，由 nanotime_sleep 执行） */
    static constexpr uint64_t kSendRetrySleepNs = 500000ULL;

    /** 阻塞等待请求槽空闲并写入单个分片；直至写入或取消/中止/断开 */
    bool sendChunkBlocking(const uint8_t *data, uint32_t len, const uint8_t *payload = nullptr, uint32_t size = 0);

    /** 尝试从 m_recvBuffer 中提取一条完整 Envelope 消息；包头异常时关闭通道 */
    bool extractBufferedMessage(std::vector<uint8_t> &message);

    /** 底层平台共享内存客户端 */
    std::unique_ptr<SharedMemoryClient> m_client;

    /** 串行化发送调用 */
    std::mutex m_sendMutex;

    /** 跨槽位分片/粘包接收累计缓冲（仅在主线程 poll 路径访问） */
    std::vector<uint8_t> m_recvBuffer;

    /** m_recvBuffer 当前已消费偏移，减少高频头部 erase 带来的 memmove */
    size_t m_recvOffset = 0U;

    /** 复用的单槽临时读取缓冲 */
    std::vector<uint8_t> m_chunkScratch;

    /** 协商后的 Envelope 头部长度（通过 envelope_header_size 动态获取） */
    uint32_t m_headerSize = 0U;

    /** 通道是否已打开 */
    std::atomic_bool m_open{false};

    /** 是否已请求取消发送（原子标志，可跨线程立即唤醒阻塞发送） */
    std::atomic_bool m_cancelled{false};

    /** 跨线程断开中止标志（由 HostFastChannel 在 open 时注入，WS 断开线程可安全置位） */
    std::shared_ptr<std::atomic_bool> m_abort;
};

#endif
