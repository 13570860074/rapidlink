#include "windows-shared-memory-client.h"

#ifdef _WIN32

#include <cstring>
#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace
{
    /**
     * 无锁 Acquire 读取序号位或休眠门控位：
     * - x86/x64 在 TSO 下对齐 32 位只读加载天然具备硬件 Acquire 序，配编译器屏障即可保持缓存行 Shared 态；
     * - ARM64/ARM64EC 配合 __dmb(_ARM64_BARRIER_ISHLD) 只读加载屏障保证 Acquire 序，避免 LOCK RMW 抢占缓存行。
     */
    inline LONG loadSequence(const volatile LONG &sequence)
    {
#if defined(__clang__) || defined(__GNUC__)
        return __atomic_load_n(&sequence, __ATOMIC_ACQUIRE);
#elif defined(_MSC_VER)
        const LONG value =
            static_cast<LONG>(__iso_volatile_load32(reinterpret_cast<const volatile __int32 *>(&sequence)));
#if defined(_M_ARM64) || defined(_M_ARM64EC) || defined(_M_HYBRID_X86_ARM64)
        __dmb(_ARM64_BARRIER_ISHLD);
#elif defined(_M_ARM)
        __dmb(_ARM_BARRIER_ISH);
#elif !defined(_M_IX86) && !defined(_M_X64)
#error "Unsupported MSVC architecture for acquire loadSequence"
#endif
        _ReadWriteBarrier();
        return value;
#else
        return ::InterlockedCompareExchange(const_cast<volatile LONG *>(&sequence), 0, 0);
#endif
    }

    /**
     * 全屏障（SEQ_CST）写入序号位或休眠门控位：
     * InterlockedExchange 自带编译器与硬件全屏障，既发布槽位长度/载荷写入，
     * 又为紧随其后的 Futex 双态门控跨变量读取提供 StoreLoad 顺序，不可降级为普通 volatile/release 写。
     */
    inline void storeSequence(volatile LONG &sequence, LONG value)
    {
        ::InterlockedExchange(&sequence, value);
    }
} // namespace

WindowsSharedMemoryClient::WindowsSharedMemoryClient()
    : m_mapping(nullptr), m_reqEvent(nullptr), m_replyEvent(nullptr), m_memory(nullptr)
{
}

WindowsSharedMemoryClient::~WindowsSharedMemoryClient()
{
    this->close();
}

bool WindowsSharedMemoryClient::open(const std::string &channelName)
{
    if (this->m_memory.load(std::memory_order_acquire) != nullptr || channelName.empty() ||
        channelName.find('\0') != std::string::npos)
    {
        return false;
    }

    const int count = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, channelName.c_str(), -1, nullptr, 0);
    if (count <= 1)
    {
        return false;
    }
    std::vector<wchar_t> name(static_cast<size_t>(count));
    if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, channelName.c_str(), -1, name.data(), count) == 0)
    {
        return false;
    }

    this->m_mapping = ::OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.data());
    if (this->m_mapping == nullptr)
    {
        return false;
    }
    SharedMemory *memory =
        static_cast<SharedMemory *>(::MapViewOfFile(this->m_mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedMemory)));
    if (memory == nullptr)
    {
        this->close();
        return false;
    }
    if (static_cast<uint32_t>(loadSequence(memory->request.sequence)) > 1U ||
        static_cast<uint32_t>(loadSequence(memory->reply.sequence)) > rapidlink::shm::kReplyNotifyOnRelease)
    {
        ::UnmapViewOfFile(memory);
        this->close();
        return false;
    }

    /** 打开服务端创建的跨进程请求/回复唤醒事件（<channelName>.r / .w） */
    std::wstring reqEventName(name.data());
    reqEventName += rapidlink::shm::kRequestSuffix;
    this->m_reqEvent = ::OpenEventW(EVENT_MODIFY_STATE, FALSE, reqEventName.c_str());
    std::wstring replyEventName(name.data());
    replyEventName += rapidlink::shm::kReplySuffix;
    this->m_replyEvent = ::OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, replyEventName.c_str());

    if (this->m_reqEvent == nullptr || this->m_replyEvent == nullptr)
    {
        ::UnmapViewOfFile(memory);
        this->close();
        return false;
    }

    this->m_faulted.store(false, std::memory_order_release);
    this->m_memory.store(memory, std::memory_order_release);
    return true;
}

void WindowsSharedMemoryClient::close()
{
    SharedMemory *memory = this->m_memory.exchange(nullptr, std::memory_order_acq_rel);
    if (memory != nullptr)
    {
        ::UnmapViewOfFile(memory);
    }
    if (this->m_reqEvent != nullptr)
    {
        ::CloseHandle(this->m_reqEvent);
        this->m_reqEvent = nullptr;
    }
    if (this->m_replyEvent != nullptr)
    {
        ::SetEvent(this->m_replyEvent);
        ::CloseHandle(this->m_replyEvent);
        this->m_replyEvent = nullptr;
    }
    if (this->m_mapping != nullptr)
    {
        ::CloseHandle(this->m_mapping);
        this->m_mapping = nullptr;
    }
}

bool WindowsSharedMemoryClient::isOpen() const
{
    return !this->m_faulted.load(std::memory_order_acquire) &&
           this->m_memory.load(std::memory_order_acquire) != nullptr;
}

bool WindowsSharedMemoryClient::hasReadableData() const
{
    const SharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
    return memory != nullptr && loadSequence(memory->reply.sequence) != 0;
}

void WindowsSharedMemoryClient::setReplyWaiting(bool waiting)
{
    SharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
    if (memory != nullptr)
    {
        storeSequence(memory->replyWaiting, waiting ? 1 : 0);
    }
}

bool WindowsSharedMemoryClient::waitForReply()
{
    if (this->m_replyEvent == nullptr || !this->isOpen())
    {
        return false;
    }
    const DWORD result = ::WaitForSingleObject(this->m_replyEvent, INFINITE);
    return result == WAIT_OBJECT_0 && this->isOpen();
}

void WindowsSharedMemoryClient::wakeReplyWaiter()
{
    if (this->m_replyEvent != nullptr)
    {
        ::SetEvent(this->m_replyEvent);
    }
}

bool WindowsSharedMemoryClient::sendBinaryMsg(const uint8_t *data, uint32_t len, const uint8_t *payload, uint32_t size)
{
    SharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
    if (memory == nullptr || data == nullptr || len == 0U || len > rapidlink::kSharedMemoryChunkBytes ||
        size > rapidlink::kSharedMemoryChunkBytes - len || (size && !payload))
    {
        return false;
    }
    auto &slot = memory->request;
    if (loadSequence(slot.sequence) != 0)
    {
        return false;
    }

    /** 先写长度与负载，再通过全屏障 InterlockedExchange 置位 sequence 发布数据 */
    slot.size = len + size;
    std::memcpy(slot.data, data, len);
    if (size)
        std::memcpy(slot.data + len, payload, size);
    storeSequence(slot.sequence, 1);

    /** Futex 双态门控：仅在服务端休眠（requestWaiting != 0）时触发 SetEvent */
    if (this->m_reqEvent != nullptr && loadSequence(memory->requestWaiting) != 0)
    {
        if (::InterlockedExchange(&memory->requestWaiting, 0) != 0)
        {
            ::SetEvent(this->m_reqEvent);
        }
    }
    return true;
}

bool WindowsSharedMemoryClient::peekReplySlot(const uint8_t *&data, uint32_t &len)
{
    data = nullptr;
    len = 0U;
    SharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
    if (memory == nullptr)
    {
        return false;
    }
    auto &slot = memory->reply;
    if (loadSequence(slot.sequence) == 0)
    {
        return false;
    }
    const uint32_t slotLen = slot.size;
    if (slotLen == 0U || slotLen > rapidlink::kSharedMemoryChunkBytes)
    {
        storeSequence(slot.sequence, 0);
        this->markFaulted();
        return false;
    }
    data = slot.data;
    len = slotLen;
    return true;
}

void WindowsSharedMemoryClient::releaseReplySlot()
{
    SharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
    /** 清零和取出唤醒标记一次完成。普通回复释放时不触发内核事件。 */
    if (memory != nullptr && ::InterlockedExchange(&memory->reply.sequence, 0) == rapidlink::shm::kReplyNotifyOnRelease)
    {
        ::SetEvent(this->m_reqEvent);
    }
}

bool WindowsSharedMemoryClient::pollOne(std::vector<uint8_t> &chunk)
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
