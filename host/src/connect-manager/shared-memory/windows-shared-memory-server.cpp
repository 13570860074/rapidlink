#include "windows-shared-memory-server.h"

#ifdef _WIN32

#include <cstring>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#include <sddl.h>
#include <string>
#include <vector>

namespace rapidlink
{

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

        /**
         * 构造面向同登录用户跨 UAC 提权边界的内核对象安全属性：
         * - DACL 显式授权当前用户 SID（无论提权与否）、Administrators 与 SYSTEM 完全访问；
         * - SACL 标记为 Medium IL（NO_WRITE_UP），使管理员 CAD 创建的共享内存与唤醒事件
         *   可被同用户的普通权限脚本进程正常读写与 SetEvent，同时仍隔离其他用户与 Low IL 沙箱。
         */
        class FSharedMemorySecurityAttributes
        {
          public:
            FSharedMemorySecurityAttributes() : m_valid(false)
            {
                std::memset(&this->m_sa, 0, sizeof(this->m_sa));

                HANDLE token = NULL;
                if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token))
                {
                    return;
                }

                DWORD needed = 0;
                ::GetTokenInformation(token, TokenUser, NULL, 0, &needed);
                if (needed == 0)
                {
                    ::CloseHandle(token);
                    return;
                }

                std::vector<uint8_t> buffer(needed);
                const BOOL ok = ::GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed);
                ::CloseHandle(token);
                if (!ok)
                {
                    return;
                }

                const TOKEN_USER *tokenUser = reinterpret_cast<const TOKEN_USER *>(buffer.data());
                LPWSTR sidText = NULL;
                if (!::ConvertSidToStringSidW(tokenUser->User.Sid, &sidText) || sidText == NULL)
                {
                    return;
                }

                std::wstring sddl = L"D:(A;;GA;;;";
                sddl += sidText;
                sddl += L")(A;;GA;;;BA)(A;;GA;;;SY)S:(ML;;NW;;;ME)";
                ::LocalFree(sidText);

                PSECURITY_DESCRIPTOR sd = NULL;
                if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, NULL) ||
                    sd == NULL)
                {
                    return;
                }

                this->m_sa.nLength = sizeof(SECURITY_ATTRIBUTES);
                this->m_sa.lpSecurityDescriptor = sd;
                this->m_sa.bInheritHandle = FALSE;
                this->m_valid = true;
            }

            ~FSharedMemorySecurityAttributes()
            {
                if (this->m_sa.lpSecurityDescriptor != NULL)
                {
                    ::LocalFree(this->m_sa.lpSecurityDescriptor);
                    this->m_sa.lpSecurityDescriptor = NULL;
                }
            }

            FSharedMemorySecurityAttributes(const FSharedMemorySecurityAttributes &) = delete;
            FSharedMemorySecurityAttributes &operator=(const FSharedMemorySecurityAttributes &) = delete;

            LPSECURITY_ATTRIBUTES get() { return this->m_valid ? &this->m_sa : NULL; }

          private:
            SECURITY_ATTRIBUTES m_sa;
            bool m_valid;
        };
    } // namespace

    std::unique_ptr<FSharedMemoryServer> FSharedMemoryServer::createNative()
    {
        return std::unique_ptr<FSharedMemoryServer>(new FWindowsSharedMemoryServer());
    }

    FWindowsSharedMemoryServer::FWindowsSharedMemoryServer()
        : m_mapping(NULL), m_reqEvent(NULL), m_replyEvent(NULL), m_memory(nullptr)
    {
    }

    FWindowsSharedMemoryServer::~FWindowsSharedMemoryServer()
    {
        this->close();
    }

    bool FWindowsSharedMemoryServer::listen(const uint32_t &client)
    {
        if (this->m_memory.load(std::memory_order_acquire) != nullptr)
        {
            return false;
        }

        this->m_dataBuffer.clear();

        /** 映射名仅含 ASCII，内核对象和握手回复共用同一个名称。 */
        const std::string baseName = "Local\\RapidLink.Runtime.SharedMemory." +
                                     std::to_string(::GetCurrentProcessId()) + "." + std::to_string(client);

        FSharedMemorySecurityAttributes security;
        LPSECURITY_ATTRIBUTES sa = security.get();

        const auto isCollision = [](HANDLE handle, DWORD err) -> bool {
            if (handle != NULL)
            {
                return err == ERROR_ALREADY_EXISTS;
            }
            return err == ERROR_ALREADY_EXISTS || err == ERROR_ACCESS_DENIED || err == ERROR_INVALID_HANDLE;
        };

        // PID 复用或 DLL 重载时可能遇到尚未释放的同名对象。全部新建成功前不修改旧对象状态。
        for (unsigned attempt = 0U; attempt < 16U; ++attempt)
        {
            const std::string candidateName = (attempt == 0U) ? baseName : (baseName + "." + std::to_string(attempt));
            const std::wstring name(candidateName.begin(), candidateName.end());
            const std::wstring requestEventName = name + shm::kRequestSuffix;
            const std::wstring replyEventName = name + shm::kReplySuffix;

            LPSECURITY_ATTRIBUTES attemptSa = sa;
            ::SetLastError(ERROR_SUCCESS);
            HANDLE mapping = ::CreateFileMappingW(INVALID_HANDLE_VALUE, attemptSa, PAGE_READWRITE, 0,
                                                  sizeof(FSharedMemory), name.c_str());
            DWORD err = ::GetLastError();
            if (mapping == NULL && attemptSa != NULL && !isCollision(NULL, err))
            {
                /** 极端环境（如 Low IL 沙箱无法标记 Medium IL）回退默认安全属性 */
                attemptSa = NULL;
                ::SetLastError(ERROR_SUCCESS);
                mapping = ::CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(FSharedMemory),
                                               name.c_str());
                err = ::GetLastError();
            }
            if (mapping == NULL)
            {
                if (isCollision(NULL, err))
                {
                    continue;
                }
                return false;
            }
            if (isCollision(mapping, err))
            {
                ::CloseHandle(mapping);
                continue;
            }

            ::SetLastError(ERROR_SUCCESS);
            HANDLE reqEvent = ::CreateEventW(attemptSa, FALSE, FALSE, requestEventName.c_str());
            err = ::GetLastError();
            if (reqEvent == NULL || isCollision(reqEvent, err))
            {
                if (reqEvent != NULL)
                {
                    ::CloseHandle(reqEvent);
                }
                ::CloseHandle(mapping);
                if (isCollision(reqEvent, err))
                {
                    continue;
                }
                return false;
            }

            ::SetLastError(ERROR_SUCCESS);
            HANDLE replyEvent = ::CreateEventW(attemptSa, FALSE, FALSE, replyEventName.c_str());
            err = ::GetLastError();
            if (replyEvent == NULL || isCollision(replyEvent, err))
            {
                if (replyEvent != NULL)
                {
                    ::CloseHandle(replyEvent);
                }
                ::CloseHandle(reqEvent);
                ::CloseHandle(mapping);
                if (isCollision(replyEvent, err))
                {
                    continue;
                }
                return false;
            }

            FSharedMemory *memory = static_cast<FSharedMemory *>(
                ::MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(FSharedMemory)));
            if (memory == nullptr)
            {
                ::CloseHandle(replyEvent);
                ::CloseHandle(reqEvent);
                ::CloseHandle(mapping);
                return false;
            }

            std::memset(memory, 0, sizeof(FSharedMemory));
            MemoryBarrier();
            this->m_mappingName = candidateName;
            this->m_mapping = mapping;
            this->m_reqEvent = reqEvent;
            this->m_replyEvent = replyEvent;
            this->m_faulted.store(false, std::memory_order_release);
            this->m_memory.store(memory, std::memory_order_release);
            return true;
        }
        return false;
    }

    bool FWindowsSharedMemoryServer::isOpen() const
    {
        return !this->m_faulted.load(std::memory_order_acquire) &&
               this->m_memory.load(std::memory_order_acquire) != nullptr;
    }

    bool FWindowsSharedMemoryServer::hasReadableData() const
    {
        const FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
        return memory != nullptr && loadSequence(memory->request.sequence) != 0;
    }

    void FWindowsSharedMemoryServer::setRequestWaiting(bool waiting)
    {
        FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
        if (memory != nullptr)
        {
            /** InterlockedExchange 带全屏障语义，保证与客户端不会丢失唤醒 */
            storeSequence(memory->requestWaiting, waiting ? 1 : 0);
        }
    }

    bool FWindowsSharedMemoryServer::waitForRequest()
    {
        if (this->m_reqEvent == NULL || !this->isOpen())
        {
            return false;
        }
        const DWORD result = ::WaitForSingleObject(this->m_reqEvent, INFINITE);
        return result == WAIT_OBJECT_0 && this->isOpen();
    }

    void FWindowsSharedMemoryServer::notifyWhenReplyWritable()
    {
        FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
        if (memory == nullptr)
        {
            return;
        }
        /** 与客户端归还槽位的 exchange 互斥。若对端先清零，直接补发唤醒，避免错过本次释放。 */
        if (::InterlockedCompareExchange(&memory->reply.sequence, shm::kReplyNotifyOnRelease, 1) == 0)
        {
            this->wakeRequestWaiter();
        }
    }

    void FWindowsSharedMemoryServer::wakeRequestWaiter()
    {
        if (this->m_reqEvent != NULL)
        {
            ::SetEvent(this->m_reqEvent);
        }
    }

    bool FWindowsSharedMemoryServer::poll()
    {
        FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
        if (memory == nullptr)
        {
            return false;
        }
        auto &slot = memory->request;
        if (loadSequence(slot.sequence) == 0)
        {
            return false;
        }
        const uint32_t len = slot.size;
        if (len == 0U || len > kSharedMemoryChunkBytes)
        {
            storeSequence(slot.sequence, 0);
            this->markFaulted();
            return false;
        }
        return this->consumeChunk(slot.data, len, [&slot] { storeSequence(slot.sequence, 0); });
    }

    void FWindowsSharedMemoryServer::close()
    {
        FSharedMemory *memory = this->m_memory.exchange(nullptr, std::memory_order_acq_rel);
        if (memory != nullptr)
        {
            ::UnmapViewOfFile(memory);
        }
        if (this->m_reqEvent != NULL)
        {
            ::SetEvent(this->m_reqEvent);
            ::CloseHandle(this->m_reqEvent);
            this->m_reqEvent = NULL;
        }
        if (this->m_replyEvent != NULL)
        {
            ::SetEvent(this->m_replyEvent);
            ::CloseHandle(this->m_replyEvent);
            this->m_replyEvent = NULL;
        }
        if (this->m_mapping != NULL)
        {
            ::CloseHandle(this->m_mapping);
            this->m_mapping = NULL;
        }
        this->m_mappingName.clear();
    }

    bool FWindowsSharedMemoryServer::sendBinaryParts(const uint8_t *head, uint32_t headLen, const uint8_t *body,
                                                     uint32_t bodyLen)
    {
        FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
        if (head == nullptr || headLen == 0U || (bodyLen > 0U && body == nullptr) ||
            headLen > kSharedMemoryChunkBytes || bodyLen > kSharedMemoryChunkBytes - headLen || memory == nullptr)
        {
            return false;
        }

        auto &slot = memory->reply;
        if (loadSequence(slot.sequence) != 0)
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
        storeSequence(slot.sequence, 1);

        /** Futex 双态门控：仅在客户端休眠（replyWaiting != 0）时触发 SetEvent */
        if (this->m_replyEvent != NULL && loadSequence(memory->replyWaiting) != 0)
        {
            if (::InterlockedExchange(&memory->replyWaiting, 0) != 0)
            {
                ::SetEvent(this->m_replyEvent);
            }
        }
        return true;
    }
} // namespace rapidlink

#endif
