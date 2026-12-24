#ifndef FSHARED_MEMORY_TRANSPORT_H
#define FSHARED_MEMORY_TRANSPORT_H

#include "shared-memory-server.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

namespace runtime
{

	/**
	 * 共享内存传输层（位于平台 Server 与 Fast Channel 连接管理层之间）。
	 *
	 * 职责：
	 * 1. 串行化发送并屏蔽底层单槽读写细节；
	 * 2. ≤ 1 MiB 消息走非阻塞写入，槽位繁忙时进入有界 FIFO 队列；
	 * 3. > 1 MiB 消息自动先刷空待发队列，再按 1 MiB 分片阻塞发送（总超时 2 秒）；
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

		/**
		 * 发送二进制消息：
		 * - len <= 1 MiB：优先直写回复槽，槽位忙时放入有界 FIFO 队列；
		 * - len >  1 MiB：先阻塞刷空队列，再按 1 MiB 分片阻塞发送，超时 2 秒或断开返回 false。
		 */
		bool send(const uint8_t *data, uint32_t len);

		/**
		 * 两段式散聚发送（32B 包头 + 负载直写共享内存槽位，零中间拼包拷贝）；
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
		bool hasPendingOutbound() const
		{
			return this->m_hasPending.load(std::memory_order_acquire);
		}

		/** 设置服务端休眠门控位（true = 休眠请求按需唤醒，false = 活跃态零系统调用） */
		void setRequestWaiting(bool waiting);

		/** 阻塞等待客户端跨进程请求唤醒；被唤醒且通道有效返回 true，关闭返回 false */
		bool waitForRequest();

		/** 主动唤醒阻塞在 waitForRequest() 的线程 */
		void wakeRequestWaiter();

		/** 立即唤醒并中止正在阻塞的发送，清空尚未写入槽位的待发队列 */
		void cancelSends();

		/** 关闭映射并清理所有发送状态 */
		void close();

		/** 注册强类型二进制消息接收回调 */
		void setRecvCallback(FSharedMemoryServer::FRecvCallback callback, void *userData);

	private:
		/** 单槽最大传输字节数（与底层共享内存槽位一致：1 MiB） */
		static constexpr uint32_t kMaxChunkBytes = FSharedMemoryServer::kChunkCapacity;

		/** 小包非阻塞待发队列总字节上限（16 MiB） */
		static constexpr size_t kMaxPendingBytes = 16U * 1024U * 1024U;

		/** 大包阻塞发送总超时时间（2 秒） */
		static constexpr auto kBlockingSendTimeout = std::chrono::seconds(2);

		/** 槽位繁忙时短自旋让出次数，超出后转为定时休眠 */
		static constexpr uint32_t kSpinYieldCount = 32U;

		/** 阻塞发送重试休眠间隔（500 微秒，由 nanotime_sleep 执行） */
		static constexpr uint64_t kSendRetrySleepNs = 500000ULL;

		/** 阻塞等待回复槽空闲并写入单个分片；写入成功返回 true，超时/取消/断开返回 false */
		bool sendChunkBlocking(const uint8_t *data, uint32_t len, const std::chrono::steady_clock::time_point &deadline);

		/** 清空待发队列并复位相关状态（需持有 m_mutex） */
		void clearPendingLocked();

		/** 保护底层 server 调用与待发队列；使用递归锁以允许接收回调内同步发送回复 */
		std::recursive_mutex m_mutex;

		/** 平台共享内存服务端实现 */
		std::unique_ptr<FSharedMemoryServer> m_server;

		/** 槽位繁忙时暂存的待发消息队列（FIFO） */
		std::deque<std::vector<uint8_t>> m_pendingMessages;

		/** 待发队列当前累计字节数 */
		size_t m_pendingBytes = 0U;

		/** 无锁标记：是否存在待发队列消息，用于 poll() 空闲时跳过加锁 */
		std::atomic_bool m_hasPending{false};

		/** 通道是否已打开 */
		std::atomic_bool m_open{false};

		/** 是否已请求取消发送（原子标志，可跨线程立即唤醒阻塞发送） */
		std::atomic_bool m_cancelled{false};
	};
} // namespace runtime

#endif
