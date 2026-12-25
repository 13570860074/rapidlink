#include "windows-shared-memory-server.h"

#ifdef _WIN32

#include <cstring>
#include <sddl.h>
#include <strsafe.h>
#include <string>
#include <vector>

namespace runtime
{

	namespace
	{
		/** 单个双向传输槽位布局（128B 缓存行对齐 + 16B 数据对齐，与客户端严格一致） */
		struct alignas(FSharedMemoryServer::kCacheLineBytes) FChunkSlot
		{
			/** 0 = 槽位可写；1 = 数据已发布，读取方消费后清零 */
			volatile LONG sequence;
			/** 本次写入的有效字节数 */
			uint32_t size;
			/** 原始字节块缓冲区（16 字节对齐，使 32B 包头后的业务负载同样 16B 对齐） */
			alignas(16) uint8_t data[FSharedMemoryServer::kChunkCapacity];
		};

		inline LONG loadSequence(volatile LONG &sequence)
		{
			return ::InterlockedCompareExchange(&sequence, 0, 0);
		}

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
				if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(
						sddl.c_str(), SDDL_REVISION_1, &sd, NULL) ||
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

			LPSECURITY_ATTRIBUTES get()
			{
				return this->m_valid ? &this->m_sa : NULL;
			}

		private:
			SECURITY_ATTRIBUTES m_sa;
			bool m_valid;
		};
	}

	/** 双向共享内存总布局：request / reply / 双侧休眠门控各自独占 128B 缓存行，彻底消除伪共享 */
	struct alignas(FSharedMemoryServer::kCacheLineBytes) FWindowsSharedMemoryServer::FSharedMemory
	{
		alignas(FSharedMemoryServer::kCacheLineBytes) FChunkSlot request;
		alignas(FSharedMemoryServer::kCacheLineBytes) FChunkSlot reply;
		/** 0 = 服务端活跃自旋（客户端零系统调用），1 = 服务端已休眠（客户端按需 SetEvent） */
		alignas(FSharedMemoryServer::kCacheLineBytes) volatile LONG requestWaiting;
		/** 0 = 客户端活跃（服务端零系统调用），1 = 客户端已休眠（服务端按需 SetEvent） */
		alignas(FSharedMemoryServer::kCacheLineBytes) volatile LONG replyWaiting;
	};
	static_assert(offsetof(FChunkSlot, data) == 16U, "FChunkSlot::data must be 16-byte aligned");
	static_assert(sizeof(FChunkSlot) % FSharedMemoryServer::kCacheLineBytes == 0U, "FChunkSlot size must align to cache line");

	FWindowsSharedMemoryServer::FWindowsSharedMemoryServer()
		: m_clientId(0U), m_mapping(NULL), m_reqEvent(NULL), m_replyEvent(NULL), m_memory(nullptr)
	{
		this->m_mappingName[0] = L'\0';
		this->m_eventName[0] = L'\0';
		this->m_replyEventName[0] = L'\0';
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

		this->m_clientId = client;
		this->m_dataBuffer.clear();

		const DWORD processId = ::GetCurrentProcessId();
		::StringCchPrintfW(this->m_mappingName, 128, L"Local\\RapidLink.Runtime.SharedMemory.%lu.%lu",
						   processId, this->m_clientId);
		::StringCchPrintfW(this->m_eventName, 140, L"%s.r", this->m_mappingName);
		::StringCchPrintfW(this->m_replyEventName, 140, L"%s.w", this->m_mappingName);

		FSharedMemorySecurityAttributes security;
		LPSECURITY_ATTRIBUTES sa = security.get();

		this->m_mapping = ::CreateFileMappingW(INVALID_HANDLE_VALUE, sa, PAGE_READWRITE, 0,
											   sizeof(FSharedMemory), this->m_mappingName);
		if (this->m_mapping == NULL && sa != NULL)
		{
			/** 极端环境（如 Low IL 沙箱无法标记 Medium IL）回退默认安全属性 */
			sa = NULL;
			this->m_mapping = ::CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
												   sizeof(FSharedMemory), this->m_mappingName);
		}
		if (this->m_mapping == NULL)
		{
			return false;
		}
		FSharedMemory *memory = static_cast<FSharedMemory *>(
			::MapViewOfFile(this->m_mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(FSharedMemory)));
		if (memory == nullptr)
		{
			this->close();
			return false;
		}

		/** 创建自动复位请求与回复唤醒事件（初始无信号，沿用同一安全属性） */
		this->m_reqEvent = ::CreateEventW(sa, FALSE, FALSE, this->m_eventName);
		if (this->m_reqEvent == NULL)
		{
			::UnmapViewOfFile(memory);
			this->close();
			return false;
		}
		this->m_replyEvent = ::CreateEventW(sa, FALSE, FALSE, this->m_replyEventName);
		if (this->m_replyEvent == NULL)
		{
			::UnmapViewOfFile(memory);
			this->close();
			return false;
		}

		std::memset(memory, 0, sizeof(FSharedMemory));
		MemoryBarrier();
		this->m_faulted.store(false, std::memory_order_release);
		this->m_memory.store(memory, std::memory_order_release);
		return true;
	}

	bool FWindowsSharedMemoryServer::isOpen() const
	{
		return !this->m_faulted.load(std::memory_order_acquire) &&
			   this->m_memory.load(std::memory_order_acquire) != nullptr;
	}

	bool FWindowsSharedMemoryServer::hasReadableData() const
	{
		FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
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
		FChunkSlot &slot = memory->request;
		if (loadSequence(slot.sequence) == 0)
		{
			return false;
		}
		const uint32_t len = slot.size;
		if (len > kChunkCapacity)
		{
			storeSequence(slot.sequence, 0);
			this->markFaulted();
			return false;
		}
		return this->consumeChunk(slot.data, len, [&slot]
								  { storeSequence(slot.sequence, 0); });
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
		this->m_mappingName[0] = L'\0';
		this->m_eventName[0] = L'\0';
		this->m_replyEventName[0] = L'\0';
	}

	bool FWindowsSharedMemoryServer::sendBinaryMsg(const uint8_t *data, uint32_t len)
	{
		return this->sendBinaryParts(data, len, nullptr, 0U);
	}

	bool FWindowsSharedMemoryServer::sendBinaryParts(const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen)
	{
		FSharedMemory *memory = this->m_memory.load(std::memory_order_acquire);
		if (head == nullptr || headLen == 0U || (bodyLen > 0U && body == nullptr) ||
			headLen > kChunkCapacity || bodyLen > kChunkCapacity - headLen || memory == nullptr)
		{
			return false;
		}

		FChunkSlot &slot = memory->reply;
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
		MemoryBarrier();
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
} // namespace runtime

#endif
