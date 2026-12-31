#ifndef FSHARED_MEMORY_TRANSPORT_H
#define FSHARED_MEMORY_TRANSPORT_H

#include "shared-memory-server.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

namespace rapidlink
{

    /**
     * 共享内存传输层（位于平台 Server 与 Fast Channel 连接管理层之间）。
     *
     * 职责：
     * 1. 串行化发送并屏蔽底层单槽读写细节；
     * 2. ≤ 1 MiB 消息走非阻塞写入，槽位繁忙时进入 FIFO 待发队列（不设上限）；
     * 3. > 1 MiB 消息自动先刷空待发队列，再按 1 MiB 分片阻塞发送直至写入或对端断开；
     *    等待期间将对端发来的消息暂存至入站缓冲（不设上限），发送完成后在下一次 poll 中按序派发；
     * 4. 支持跨线程立即取消发送（cancelSends/close）与高频轮询无锁快返。
     */
    class FSharedMemoryTransport
    {
      public:
        explicit FSharedMemoryTransport(std::unique_ptr<FSharedMemoryServer> server);
        ~FSharedMemoryTransport();

        FSharedMemoryTransport(const FSharedMemoryTransport &) = delete;
        FSharedMemoryTransport &operator=(const FSharedMemoryTransport &) = delete;

        /** 创建共享内存映射并复位传输状态（传入协商后的 Envelope 协议版本） */
        bool listen(uint32_t clientId, uint32_t envelopeVersion = 0U);

        /** 仅在 listen 成功后、通道关闭前读取实际创建的映射名 */
        const std::string &mappingName() const { return this->m_server->mappingName(); }

        /**
         * 发送二进制消息：
         * - len <= 1 MiB：优先直写回复槽，槽位忙时放入 FIFO 待发队列（不设上限）；
         * - len >  1 MiB：先阻塞刷空队列，再按 1 MiB 分片阻塞发送，直至写入成功或对端断开/取消。
         */
        bool send(const uint8_t *data, uint32_t len);

        /**
         * 两段式散聚发送（48B 包头 + 负载直写共享内存槽位，零中间拼包拷贝）；
         * 超出单槽容量或槽位繁忙时自动回退分片阻塞/队列路径。
         */
        bool sendParts(const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen);

        /** 尝试刷新一条待发队列消息并轮询一次接收槽；有任何收发进展时返回 true */
        bool poll();

        /** 判断传输通道是否仍可用 */
        bool isOpen() const;

        /** 无锁检查请求槽位是否有未消费数据 */
        bool hasReadableData() const;

        /** 无锁检查是否存在尚未写入回复槽的待发消息 */
        bool hasPendingOutbound() const { return this->m_hasPending.load(std::memory_order_acquire); }

        /** 诊断时对两条队列采样，正常收发路径无需额外更新计数器。 */
        struct FQueueDepth
        {
            size_t outbound;
            size_t deferredInbound;
        };

        FQueueDepth queueDepth()
        {
            std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
            return {this->m_pendingMessages.size(), this->m_deferredRecv.size()};
        }

        /** 无锁检查是否存在阻塞发送期间暂存的入站消息 */
        bool hasDeferredInbound() const { return this->m_hasDeferredRecv.load(std::memory_order_acquire); }

        /** 设置服务端休眠门控位（true = 休眠请求按需唤醒，false = 活跃态零系统调用） */
        void setRequestWaiting(bool waiting);

        /** 阻塞等待客户端跨进程请求唤醒；被唤醒且通道有效返回 true，关闭返回 false */
        bool waitForRequest();

        /** 主动唤醒阻塞在 waitForRequest() 的线程 */
        void wakeRequestWaiter();

        /** 仅原子置位以中止阻塞发送，待发队列由 close() 清理。 */
        void cancelSends();

        /** 关闭映射并清理所有发送状态 */
        void close();

        /** 注册强类型二进制消息接收回调 */
        void setRecvCallback(FSharedMemoryServer::FRecvCallback callback, void *userData);

      private:
        /** 槽位繁忙时短自旋让出次数，超出后转为定时休眠 */
        static constexpr uint32_t kSpinYieldCount = 32U;

        /** 阻塞发送重试休眠间隔（500 微秒，由 nanotime_sleep 执行） */
        static constexpr uint64_t kSendRetrySleepNs = 500000ULL;

        /** 底层 server 接收回调桥接（阻塞发送期间暂存，常态直接透传） */
        static void onServerRecv(void *userData, const uint8_t *data, uint32_t len);

        /** 阻塞等待回复槽空闲并写入单个分片；等待期间仅搬运对端入站消息不派发，直至写入或取消/断开 */
        bool sendChunkBlocking(const uint8_t *data, uint32_t len, const uint8_t *tail = nullptr, uint32_t tailLen = 0U);

        /** 在持有 m_mutex 时将请求槽可读数据搬运至 m_deferredRecv（不触发业务回调） */
        void drainIncomingLocked();

        /** 在不持有 m_mutex 时按 FIFO 顺序派发阻塞发送期间暂存的入站消息 */
        bool deliverDeferred();

        /** 清空待发与暂存入站队列并复位相关状态（需持有 m_mutex） */
        void clearPendingLocked();

        /** 保护底层 server 调用与待发队列；使用递归锁以允许接收回调内同步发送回复 */
        std::recursive_mutex m_mutex;

        /** 平台共享内存服务端实现 */
        std::unique_ptr<FSharedMemoryServer> m_server;

        /** 槽位繁忙时暂存的待发消息队列（FIFO，不设上限） */
        std::deque<std::vector<uint8_t>> m_pendingMessages;

        /** 无锁标记：是否存在待发队列消息，用于 poll() 空闲时跳过加锁 */
        std::atomic_bool m_hasPending{false};

        /** 上层注册的接收回调与上下文 */
        FSharedMemoryServer::FRecvCallback m_userRecvCallback = nullptr;
        void *m_userRecvUserData = nullptr;

        /** 是否处于阻塞发送搬运模式（仅主线程访问） */
        bool m_deferRecv = false;

        /** 阻塞发送期间收到的完整入站消息（FIFO，不设上限） */
        std::deque<std::vector<uint8_t>> m_deferredRecv;

        /** 无锁标记：是否存在暂存入站消息 */
        std::atomic_bool m_hasDeferredRecv{false};

        /** 通道是否已打开 */
        std::atomic_bool m_open{false};

        /** 是否已请求取消发送（原子标志，可跨线程立即唤醒阻塞发送） */
        std::atomic_bool m_cancelled{false};
    };
} // namespace rapidlink

#endif
