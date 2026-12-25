#include "posix-shared-memory-server.h"

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace runtime
{

	namespace
	{
		/** 单个双向传输槽位布局（128B 缓存行对齐 + 16B 数据对齐，与客户端严格一致） */
		struct alignas(FSharedMemoryServer::kCacheLineBytes) FChunkSlot
		{
			/** 0 = 槽位可写；1 = 数据已发布，读取方消费后清零 */
			volatile uint32_t sequence;
			/** 本次写入的有效字节数 */
			uint32_t size;
			/** 原始字节块缓冲区（16 字节对齐，使 32B 包头后的业务负载同样 16B 对齐） */
			alignas(16) uint8_t data[FSharedMemoryServer::kChunkCapacity];
		};

		/** acquire 语义读取原子位 */
		inline uint32_t loadSequence(const volatile uint32_t &sequence)
		{
			return __atomic_load_n(&sequence, __ATOMIC_ACQUIRE);
		}

		/** release 语义写入原子位 */
		inline void storeSequence(volatile uint32_t &sequence, uint32_t value)
		{
			__atomic_store_n(&sequence, value, __ATOMIC_RELEASE);
		}
	}

	/** 双向共享内存总布局：request / reply / 双侧休眠门控各自独占 128B 缓存行，彻底消除伪共享 */
	struct alignas(FSharedMemoryServer::kCacheLineBytes) FPosixSharedMemoryServer::FSharedMemory
	{
		alignas(FSharedMemoryServer::kCacheLineBytes) FChunkSlot request;
		alignas(FSharedMemoryServer::kCacheLineBytes) FChunkSlot reply;
		/** 0 = 服务端活跃自旋（客户端零系统调用），1 = 服务端已休眠（客户端按需 sem_post） */
		alignas(FSharedMemoryServer::kCacheLineBytes) volatile uint32_t requestWaiting;
		/** 0 = 客户端活跃（服务端零系统调用），1 = 客户端已休眠（服务端按需 sem_post） */
		alignas(FSharedMemoryServer::kCacheLineBytes) volatile uint32_t replyWaiting;
	};
	static_assert(offsetof(FChunkSlot, data) == 16U, "FChunkSlot::data must be 16-byte aligned");
	static_assert(sizeof(FChunkSlot) % FSharedMemoryServer::kCacheLineBytes == 0U, "FChunkSlot size must align to cache line");

	FPosixSharedMemoryServer::FPosixSharedMemoryServer()
		: m_clientId(0U), m_fd(-1), m_reqSem(SEM_FAILED), m_replySem(SEM_FAILED), m_memory(nullptr)
	{
		this->m_mappingName[0] = '\0';
		this->m_semName[0] = '\0';
		this->m_replySemName[0] = '\0';
	}

	FPosixSharedMemoryServer::~FPosixSharedMemoryServer()
	{
		this->close();
	}

	bool FPosixSharedMemoryServer::listen(const uint32_t &client)
	{
		if (this->m_memory.load(std::memory_order_acquire) != nullptr)
		{
			return false;
		}

		this->m_clientId = client;
		this->m_dataBuffer.clear();

		/** macOS 名称需带前导斜杠且总长度不超过 31 字符 */
		std::snprintf(this->m_mappingName, sizeof(this->m_mappingName), "/rpl.shm.%u.%u",
					  static_cast<unsigned int>(::getpid()), static_cast<unsigned int>(this->m_clientId));
		std::snprintf(this->m_semName, sizeof(this->m_semName), "%s.r", this->m_mappingName);
		std::snprintf(this->m_replySemName, sizeof(this->m_replySemName), "%s.w", this->m_mappingName);

		/** 独占创建共享内存映射 */
		this->m_fd = ::shm_open(this->m_mappingName, O_RDWR | O_CREAT | O_EXCL, 0600);
		if (this->m_fd < 0 || ::ftruncate(this->m_fd, sizeof(FSharedMemory)) != 0)
		{
			this->close();
			return false;
		}

		void *mapped = ::mmap(NULL, sizeof(FSharedMemory), PROT_READ | PROT_WRITE, MAP_SHARED, this->m_fd, 0);
		if (mapped == MAP_FAILED)
		{
			this->close();
			return false;
		}

		/** 创建跨进程请求与回复唤醒信号量（清理同 PID 残留名后独占创建，初值 0） */
		::sem_unlink(this->m_semName);
		this->m_reqSem = ::sem_open(this->m_semName, O_CREAT | O_EXCL, 0600, 0U);
		if (this->m_reqSem == SEM_FAILED)
		{
			::munmap(mapped, sizeof(FSharedMemory));
			this->close();
			return false;
		}
		::sem_unlink(this->m_replySemName);
		this->m_replySem = ::sem_open(this->m_replySemName, O_CREAT | O_EXCL, 0600, 0U);
		if (this->m_replySem == SEM_FAILED)
		{
			::munmap(mapped, sizeof(FSharedMemory));
			this->close();
			return false;
		}

		FSharedMemory *memory = static_cast<FSharedMemory *>(mapped);
		std::memset(memory, 0, sizeof(FSharedMemory));
		this->m_faulted.store(false, std::memory_order_release);
		this->m_memory.store(memory, std::memory_order_release);
		return true;
	}

	bool FPosixSharedMemoryServer::isOpen() const
	{
		return !this->m_faulted.load(std::memory_order_acquire) &&
			   this->m_memory.load(std::memory_order_acquire) != nullptr;
	}

	bool FPosixSharedMemoryServer::hasReadableData() const
	{
		const FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
		return memory != nullptr && loadSequence(memory->request.sequence) != 0U;
	}

	void FPosixSharedMemoryServer::setRequestWaiting(bool waiting)
	{
		FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
		if (memory != nullptr)
		{
			/** SEQ_CST 写入保证与客户端“写 sequence -> 读 requestWaiting”形成全序，杜绝丢失唤醒 */
			__atomic_store_n(&memory->requestWaiting, waiting ? 1U : 0U, __ATOMIC_SEQ_CST);
		}
	}

	bool FPosixSharedMemoryServer::waitForRequest()
	{
		if (this->m_reqSem == SEM_FAILED || !this->isOpen())
		{
			return false;
		}
		while (::sem_wait(this->m_reqSem) != 0)
		{
			if (errno != EINTR)
			{
				return false;
			}
			if (!this->isOpen())
			{
				return false;
			}
		}
		return this->isOpen();
	}

	void FPosixSharedMemoryServer::wakeRequestWaiter()
	{
		if (this->m_reqSem != SEM_FAILED)
		{
			::sem_post(this->m_reqSem);
		}
	}

	bool FPosixSharedMemoryServer::poll()
	{
		FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
		if (memory == nullptr)
		{
			return false;
		}
		FChunkSlot &slot = memory->request;
		if (loadSequence(slot.sequence) == 0U)
		{
			return false;
		}
		const uint32_t len = slot.size;
		if (len > kChunkCapacity)
		{
			storeSequence(slot.sequence, 0U);
			this->markFaulted();
			return false;
		}
		return this->consumeChunk(slot.data, len, [&slot]
								  { storeSequence(slot.sequence, 0U); });
	}

	void FPosixSharedMemoryServer::close()
	{
		FSharedMemory *memory = this->m_memory.exchange(nullptr, std::memory_order_acq_rel);
		if (memory != nullptr)
		{
			::munmap(memory, sizeof(FSharedMemory));
		}
		if (this->m_reqSem != SEM_FAILED)
		{
			::sem_post(this->m_reqSem);
			::sem_close(this->m_reqSem);
			this->m_reqSem = SEM_FAILED;
		}
		if (this->m_replySem != SEM_FAILED)
		{
			::sem_post(this->m_replySem);
			::sem_close(this->m_replySem);
			this->m_replySem = SEM_FAILED;
		}
		if (this->m_semName[0] != '\0')
		{
			::sem_unlink(this->m_semName);
			this->m_semName[0] = '\0';
		}
		if (this->m_replySemName[0] != '\0')
		{
			::sem_unlink(this->m_replySemName);
			this->m_replySemName[0] = '\0';
		}
		if (this->m_fd >= 0)
		{
			if (this->m_mappingName[0] != '\0')
			{
				::shm_unlink(this->m_mappingName);
			}
			::close(this->m_fd);
			this->m_fd = -1;
		}
		this->m_mappingName[0] = '\0';
	}

	bool FPosixSharedMemoryServer::sendBinaryMsg(const uint8_t *data, uint32_t len)
	{
		return this->sendBinaryParts(data, len, nullptr, 0U);
	}

	bool FPosixSharedMemoryServer::sendBinaryParts(const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen)
	{
		FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
		if (head == nullptr || headLen == 0U || (bodyLen > 0U && body == nullptr) ||
			headLen > kChunkCapacity || bodyLen > kChunkCapacity - headLen || memory == nullptr)
		{
			return false;
		}

		FChunkSlot &slot = memory->reply;
		if (loadSequence(slot.sequence) != 0U)
		{
			return false;
		}

		const uint32_t totalLen = headLen + bodyLen;
		slot.size = totalLen;
		std::memcpy(slot.data, head, headLen);
		if (bodyLen > 0U)
		{
			std::memcpy(slot.data + headLen, body, bodyLen);
		}
		storeSequence(slot.sequence, 1U);

		/** Futex 双态门控：仅在客户端休眠（replyWaiting != 0）时触发跨进程 sem_post */
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		if (this->m_replySem != SEM_FAILED && loadSequence(memory->replyWaiting) != 0U)
		{
			if (__atomic_exchange_n(&memory->replyWaiting, 0U, __ATOMIC_ACQ_REL) != 0U)
			{
				::sem_post(this->m_replySem);
			}
		}
		return true;
	}
} // namespace runtime

#endif
