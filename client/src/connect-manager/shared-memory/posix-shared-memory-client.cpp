#include "posix-shared-memory-client.h"

#if defined(__APPLE__) || defined(__linux__)

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace
{
	/** 单个双向传输槽位布局（128B 缓存行对齐 + 16B 数据对齐，与 runtime 服务端严格一致） */
	struct alignas(SharedMemoryClient::kCacheLineBytes) ChunkSlot
	{
		/** 0 = 槽位可写；1 = 数据已发布，读取方消费后清零 */
		volatile uint32_t sequence;
		/** 本次写入的有效字节数 */
		uint32_t size;
		/** 原始字节块缓冲区（16 字节对齐，与 runtime 侧 FChunkSlot::data 严格一致） */
		alignas(16) uint8_t data[SharedMemoryClient::kChunkCapacity];
	};

	inline uint32_t loadSequence(const volatile uint32_t &sequence)
	{
		return __atomic_load_n(&sequence, __ATOMIC_ACQUIRE);
	}

	inline void storeSequence(volatile uint32_t &sequence, uint32_t value)
	{
		__atomic_store_n(&sequence, value, __ATOMIC_RELEASE);
	}
}

/** 双向共享内存总布局：须与 runtime 侧 FSharedMemory 字节级一致（各自独占 128B 缓存行防伪共享） */
struct alignas(SharedMemoryClient::kCacheLineBytes) PosixSharedMemoryClient::SharedMemory
{
	alignas(SharedMemoryClient::kCacheLineBytes) ChunkSlot request;
	alignas(SharedMemoryClient::kCacheLineBytes) ChunkSlot reply;
	/** 0 = 服务端活跃自旋（零系统调用），1 = 服务端休眠（按需 sem_post 唤醒） */
	alignas(SharedMemoryClient::kCacheLineBytes) volatile uint32_t requestWaiting;
	/** 0 = 客户端活跃（服务端零系统调用），1 = 客户端休眠（服务端按需 sem_post 唤醒） */
	alignas(SharedMemoryClient::kCacheLineBytes) volatile uint32_t replyWaiting;
};
static_assert(offsetof(ChunkSlot, data) == 16U, "ChunkSlot::data must be 16-byte aligned");
static_assert(sizeof(ChunkSlot) % SharedMemoryClient::kCacheLineBytes == 0U, "ChunkSlot size must align to cache line");

PosixSharedMemoryClient::PosixSharedMemoryClient()
	: m_fd(-1), m_reqSem(SEM_FAILED), m_replySem(SEM_FAILED), m_memory(nullptr)
{
}

PosixSharedMemoryClient::~PosixSharedMemoryClient()
{
	this->close();
}

bool PosixSharedMemoryClient::open(const std::string &channelName)
{
	if (this->m_memory.load(std::memory_order_acquire) != nullptr ||
		channelName.empty() || channelName.front() != '/' ||
		channelName.find('\0') != std::string::npos)
	{
		return false;
	}

	this->m_fd = ::shm_open(channelName.c_str(), O_RDWR, 0600);
	if (this->m_fd < 0)
	{
		return false;
	}

	/** 确认服务端已完成 ftruncate 扩充尺寸，避免映射过小触发总线错误 */
	struct stat info = {};
	if (::fstat(this->m_fd, &info) != 0 || info.st_size < static_cast<off_t>(sizeof(SharedMemory)))
	{
		this->close();
		return false;
	}

	void *mapped = ::mmap(nullptr, sizeof(SharedMemory), PROT_READ | PROT_WRITE, MAP_SHARED, this->m_fd, 0);
	if (mapped == MAP_FAILED)
	{
		this->close();
		return false;
	}

	SharedMemory *memory = static_cast<SharedMemory *>(mapped);
	if (loadSequence(memory->request.sequence) > 1U || loadSequence(memory->reply.sequence) > 1U)
	{
		::munmap(memory, sizeof(SharedMemory));
		this->close();
		return false;
	}

	/** 打开服务端创建的跨进程请求/回复唤醒信号量（不存在时优雅降级为空） */
	const std::string reqSemName = channelName + ".r";
	this->m_reqSem = ::sem_open(reqSemName.c_str(), 0);
	const std::string replySemName = channelName + ".w";
	this->m_replySem = ::sem_open(replySemName.c_str(), 0);

	this->m_faulted.store(false, std::memory_order_release);
	this->m_memory.store(memory, std::memory_order_release);
	return true;
}

void PosixSharedMemoryClient::close()
{
	SharedMemory *memory = this->m_memory.exchange(nullptr, std::memory_order_acq_rel);
	if (memory != nullptr)
	{
		::munmap(memory, sizeof(SharedMemory));
	}
	if (this->m_reqSem != SEM_FAILED)
	{
		::sem_close(this->m_reqSem);
		this->m_reqSem = SEM_FAILED;
	}
	if (this->m_replySem != SEM_FAILED)
	{
		::sem_post(this->m_replySem);
		::sem_close(this->m_replySem);
		this->m_replySem = SEM_FAILED;
	}
	if (this->m_fd >= 0)
	{
		::close(this->m_fd);
		this->m_fd = -1;
	}
}

bool PosixSharedMemoryClient::isOpen() const
{
	return !this->m_faulted.load(std::memory_order_acquire) &&
		   this->m_memory.load(std::memory_order_acquire) != nullptr;
}

bool PosixSharedMemoryClient::hasReadableData() const
{
	const SharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
	return memory != nullptr && loadSequence(memory->reply.sequence) != 0U;
}

void PosixSharedMemoryClient::setReplyWaiting(bool waiting)
{
	SharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
	if (memory != nullptr)
	{
		__atomic_store_n(&memory->replyWaiting, waiting ? 1U : 0U, __ATOMIC_SEQ_CST);
	}
}

bool PosixSharedMemoryClient::waitForReply()
{
	if (this->m_replySem == SEM_FAILED || !this->isOpen())
	{
		return false;
	}
	while (::sem_wait(this->m_replySem) != 0)
	{
		if (errno != EINTR || !this->isOpen())
		{
			return false;
		}
	}
	return this->isOpen();
}

void PosixSharedMemoryClient::wakeReplyWaiter()
{
	if (this->m_replySem != SEM_FAILED)
	{
		::sem_post(this->m_replySem);
	}
}

bool PosixSharedMemoryClient::sendBinaryMsg(const uint8_t *data, uint32_t len)
{
	SharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
	if (memory == nullptr || data == nullptr || len == 0U || len > kChunkCapacity)
	{
		return false;
	}
	ChunkSlot &slot = memory->request;
	if (loadSequence(slot.sequence) != 0U)
	{
		return false;
	}

	/** 先写长度与负载，再置位 sequence 发布数据 */
	slot.size = len;
	std::memcpy(slot.data, data, len);
	storeSequence(slot.sequence, 1U);

	/**
	 * Futex 双态门控：全屏障后检查 requestWaiting。
	 * 热路径（requestWaiting == 0）直接返回，零系统调用；
	 * 冷路径（requestWaiting == 1）原子消耗标志并 sem_post 唤醒服务端（~15us 恢复）。
	 */
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	if (this->m_reqSem != SEM_FAILED && loadSequence(memory->requestWaiting) != 0U)
	{
		if (__atomic_exchange_n(&memory->requestWaiting, 0U, __ATOMIC_ACQ_REL) != 0U)
		{
			::sem_post(this->m_reqSem);
		}
	}
	return true;
}

bool PosixSharedMemoryClient::peekReplySlot(const uint8_t *&data, uint32_t &len)
{
	data = nullptr;
	len = 0U;
	SharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
	if (memory == nullptr)
	{
		return false;
	}
	ChunkSlot &slot = memory->reply;
	if (loadSequence(slot.sequence) == 0U)
	{
		return false;
	}
	const uint32_t slotLen = slot.size;
	if (slotLen == 0U || slotLen > kChunkCapacity)
	{
		storeSequence(slot.sequence, 0U);
		this->markFaulted();
		return false;
	}
	data = slot.data;
	len = slotLen;
	return true;
}

void PosixSharedMemoryClient::releaseReplySlot()
{
	SharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
	if (memory != nullptr)
	{
		storeSequence(memory->reply.sequence, 0U);
	}
}

bool PosixSharedMemoryClient::pollOne(std::vector<uint8_t> &chunk)
{
	const uint8_t *data = nullptr;
	uint32_t len = 0U;
	if (!this->peekReplySlot(data, len))
	{
		return false;
	}
	chunk.assign(data, data + len);
	this->releaseReplySlot();
	return true;
}

#endif
