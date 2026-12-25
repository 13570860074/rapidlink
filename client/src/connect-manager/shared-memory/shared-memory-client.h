#ifndef RAPIDLINK_CLIENT_SHARED_MEMORY_CLIENT_H
#define RAPIDLINK_CLIENT_SHARED_MEMORY_CLIENT_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

/**
 * 共享内存客户端抽象基类（对应 runtime 侧 FSharedMemoryServer）。
 *
 * 约定双向单槽布局（request: 客户端写/服务端读；reply: 服务端写/客户端读）。
 * 平台子类仅负责非阻塞单槽读写与原子同步，分片阻塞发送与流式合包由 SharedMemoryTransport 承担。
 */
class SharedMemoryClient
{
public:
	/** 跨进程共享内存缓存行对齐字节数（与 runtime 服务端严格一致，防伪共享） */
	static constexpr size_t kCacheLineBytes = 128U;

	/** 单个请求/回复槽位的最大负载字节数（须与 runtime 服务端严格一致） */
	static constexpr uint32_t kChunkCapacity = 1024U * 1024U;

	/** 接收方向允许重组的最大单条消息字节数（兼容 > 1 MiB 分片，同时防异常包头耗尽内存） */
	static constexpr uint32_t kMaxMessageBytes = 64U * 1024U * 1024U;

	virtual ~SharedMemoryClient() = default;

	/** 按 WebSocket 握手提供的名称打开 runtime 创建的共享内存映射 */
	virtual bool open(const std::string &channelName) = 0;

	/** 解除当前进程的内存映射（底层对象名称清理权归 runtime 服务端） */
	virtual void close() = 0;

	/** 无锁判断当前映射是否有效 */
	virtual bool isOpen() const = 0;

	/** 无锁检查回复槽位当前是否有未消费数据，用于高频轮询跳过多余开销 */
	virtual bool hasReadableData() const = 0;

	/** 设置客户端休眠门控位（true = 休眠等待服务端按需唤醒，false = 活跃态零系统调用） */
	virtual void setReplyWaiting(bool waiting) = 0;

	/** 阻塞等待服务端触发跨进程回复唤醒；被正常唤醒且通道仍打开时返回 true，关闭时返回 false */
	virtual bool waitForReply() = 0;

	/** 主动唤醒阻塞在 waitForReply() 的线程（用于关闭通道时安全退出） */
	virtual void wakeReplyWaiter() = 0;

	/** 非阻塞向请求槽写入单个分片（len <= kChunkCapacity）；槽位忙时返回 false */
	virtual bool sendBinaryMsg(const uint8_t *data, uint32_t len) = 0;

	/** 非阻塞读取并归还一个回复槽位（写入 chunk，复用其已有容量） */
	virtual bool pollOne(std::vector<uint8_t> &chunk) = 0;

	/** 非阻塞窥视回复槽只读视图（无拷贝）；返回 true 后调用方必须及时调用 releaseReplySlot() 归还槽位 */
	virtual bool peekReplySlot(const uint8_t *&data, uint32_t &len) = 0;

	/** 归还当前回复槽位（清零 sequence 允许服务端写入下一块） */
	virtual void releaseReplySlot() = 0;

protected:
	/** 标记协议故障并唤醒阻塞监听线程，避免在 pollOne 内直接 munmap/sem_close 引发并发冲突 */
	void markFaulted()
	{
		this->m_faulted.store(true, std::memory_order_release);
		this->wakeReplyWaiter();
	}

	/** 故障标记（true 时 isOpen() 返回 false，交由上层先 join 唤醒线程再释放底层资源） */
	std::atomic_bool m_faulted{false};
};

/** 按当前编译平台创建对应的共享内存客户端实例 */
std::unique_ptr<SharedMemoryClient> createSharedMemoryClient();

#endif
