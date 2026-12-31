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
    inline uint32_t loadSequence(const volatile uint32_t &sequence)
    {
        return __atomic_load_n(&sequence, __ATOMIC_ACQUIRE);
    }

    inline void storeSequence(volatile uint32_t &sequence, uint32_t value)
    {
        __atomic_store_n(&sequence, value, __ATOMIC_RELEASE);
    }
} // namespace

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
    if (this->m_memory.load(std::memory_order_acquire) != nullptr || channelName.empty() ||
        channelName.front() != '/' || channelName.find('\0') != std::string::npos)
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
    if (loadSequence(memory->request.sequence) > 1U ||
        loadSequence(memory->reply.sequence) > rapidlink::shm::kReplyNotifyOnRelease)
    {
        ::munmap(memory, sizeof(SharedMemory));
        this->close();
        return false;
    }

    /** 打开服务端创建的请求和回复信号量。任一不可用时退回 WebSocket。 */
    const std::string reqSemName = channelName + rapidlink::shm::kRequestSuffix;
    this->m_reqSem = ::sem_open(reqSemName.c_str(), 0);
    const std::string replySemName = channelName + rapidlink::shm::kReplySuffix;
    this->m_replySem = ::sem_open(replySemName.c_str(), 0);

    if (this->m_reqSem == SEM_FAILED || this->m_replySem == SEM_FAILED)
    {
        ::munmap(memory, sizeof(SharedMemory));
        this->close();
        return false;
    }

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
        storeSequence(memory->replyWaiting, waiting ? 1U : 0U);
        if (waiting)
        {
            /** 先发布休眠标志，再复查回复槽。与宿主发布回复后检查标志的屏障配对。 */
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
        }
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

bool PosixSharedMemoryClient::sendBinaryMsg(const uint8_t *data, uint32_t len, const uint8_t *payload, uint32_t size)
{
    SharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
    if (memory == nullptr || data == nullptr || len == 0U || len > rapidlink::kSharedMemoryChunkBytes ||
        size > rapidlink::kSharedMemoryChunkBytes - len || (size && !payload))
    {
        return false;
    }
    auto &slot = memory->request;
    if (loadSequence(slot.sequence) != 0U)
    {
        return false;
    }

    /** 先写长度与负载，再置位 sequence 发布数据 */
    slot.size = len + size;
    std::memcpy(slot.data, data, len);
    if (size)
        std::memcpy(slot.data + len, payload, size);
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
    auto &slot = memory->reply;
    if (loadSequence(slot.sequence) == 0U)
    {
        return false;
    }
    const uint32_t slotLen = slot.size;
    if (slotLen == 0U || slotLen > rapidlink::kSharedMemoryChunkBytes)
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
    /** 清零和取出唤醒标记一次完成。普通回复释放时不触发内核事件。 */
    if (memory != nullptr &&
        __atomic_exchange_n(&memory->reply.sequence, 0U, __ATOMIC_RELEASE) == rapidlink::shm::kReplyNotifyOnRelease)
    {
        ::sem_post(this->m_reqSem);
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
