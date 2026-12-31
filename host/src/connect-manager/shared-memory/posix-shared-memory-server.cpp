#include "posix-shared-memory-server.h"

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rapidlink
{

    namespace
    {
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
    } // namespace

    std::unique_ptr<FSharedMemoryServer> FSharedMemoryServer::createNative()
    {
        return std::unique_ptr<FSharedMemoryServer>(new FPosixSharedMemoryServer());
    }

    FPosixSharedMemoryServer::FPosixSharedMemoryServer()
        : m_fd(-1), m_reqSem(SEM_FAILED), m_replySem(SEM_FAILED), m_memory(nullptr)
    {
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

        this->m_dataBuffer.clear();

        // PID 复用时可能遇到异常退出遗留的映射。仅对重名换用短后缀，保留已有对象。
        const std::string baseName = "/rpl.shm." + std::to_string(::getpid()) + "." + std::to_string(client);
        this->m_mappingName = baseName;
        for (unsigned attempt = 0; attempt < 4; ++attempt)
        {
            if (attempt != 0)
            {
                this->m_mappingName = baseName + "." + std::to_string(attempt);
            }
            this->m_fd = ::shm_open(this->m_mappingName.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
            if (this->m_fd >= 0 || errno != EEXIST)
            {
                break;
            }
        }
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

        /** 信号量与最终选中的映射同名并附加方向后缀，macOS 总长度不超过 31 字符。 */
        this->m_semName = this->m_mappingName + shm::kRequestSuffix;
        this->m_replySemName = this->m_mappingName + shm::kReplySuffix;
        ::sem_unlink(this->m_semName.c_str());
        this->m_reqSem = ::sem_open(this->m_semName.c_str(), O_CREAT | O_EXCL, 0600, 0U);
        if (this->m_reqSem == SEM_FAILED)
        {
            ::munmap(mapped, sizeof(FSharedMemory));
            this->close();
            return false;
        }
        ::sem_unlink(this->m_replySemName.c_str());
        this->m_replySem = ::sem_open(this->m_replySemName.c_str(), O_CREAT | O_EXCL, 0600, 0U);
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
            storeSequence(memory->requestWaiting, waiting ? 1U : 0U);
            if (waiting)
            {
                /** 先发布休眠标志，再复查请求槽。与客户端发布请求后检查标志的屏障配对。 */
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
            }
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

    void FPosixSharedMemoryServer::notifyWhenReplyWritable()
    {
        FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
        if (memory == nullptr)
        {
            return;
        }
        /** 与客户端归还槽位的 exchange 互斥。若对端先清零，直接补发唤醒，避免错过本次释放。 */
        uint32_t expected = 1U;
        if (!__atomic_compare_exchange_n(&memory->reply.sequence, &expected, shm::kReplyNotifyOnRelease, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) &&
            expected == 0U)
        {
            this->wakeRequestWaiter();
        }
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
        auto &slot = memory->request;
        if (loadSequence(slot.sequence) == 0U)
        {
            return false;
        }
        const uint32_t len = slot.size;
        if (len == 0U || len > kSharedMemoryChunkBytes)
        {
            storeSequence(slot.sequence, 0U);
            this->markFaulted();
            return false;
        }
        return this->consumeChunk(slot.data, len, [&slot] { storeSequence(slot.sequence, 0U); });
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
            ::sem_unlink(this->m_semName.c_str());
            this->m_reqSem = SEM_FAILED;
        }
        if (this->m_replySem != SEM_FAILED)
        {
            ::sem_post(this->m_replySem);
            ::sem_close(this->m_replySem);
            ::sem_unlink(this->m_replySemName.c_str());
            this->m_replySem = SEM_FAILED;
        }
        if (this->m_fd >= 0)
        {
            ::shm_unlink(this->m_mappingName.c_str());
            ::close(this->m_fd);
            this->m_fd = -1;
        }
        this->m_mappingName.clear();
    }

    bool FPosixSharedMemoryServer::sendBinaryParts(const uint8_t *head, uint32_t headLen, const uint8_t *body,
                                                   uint32_t bodyLen)
    {
        FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
        if (head == nullptr || headLen == 0U || (bodyLen > 0U && body == nullptr) ||
            headLen > kSharedMemoryChunkBytes || bodyLen > kSharedMemoryChunkBytes - headLen || memory == nullptr)
        {
            return false;
        }

        auto &slot = memory->reply;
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
} // namespace rapidlink

#endif
