#include "shared-memory-transport.h"
#ifndef __EMSCRIPTEN__
#include "nanotime.h"
#endif

#include <algorithm>
#include <thread>

namespace runtime
{

	constexpr uint32_t FSharedMemoryTransport::kMaxChunkBytes;
	constexpr std::chrono::seconds FSharedMemoryTransport::kBlockingSendTimeout;

	FSharedMemoryTransport::FSharedMemoryTransport(std::unique_ptr<FSharedMemoryServer> server)
		: m_server(std::move(server))
	{
	}

	FSharedMemoryTransport::~FSharedMemoryTransport()
	{
		this->close();
	}

	bool FSharedMemoryTransport::listen(uint32_t clientId, uint32_t envelopeVersion)
	{
		std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
		if (this->m_server == nullptr || this->m_open.load(std::memory_order_acquire))
		{
			return false;
		}
		if (!this->m_server->setEnvelopeVersion(envelopeVersion))
		{
			return false;
		}
		if (!this->m_server->listen(clientId))
		{
			return false;
		}
		this->clearPendingLocked();
		this->m_cancelled.store(false, std::memory_order_release);
		this->m_open.store(true, std::memory_order_release);
		return true;
	}

	void FSharedMemoryTransport::clearPendingLocked()
	{
		this->m_pendingMessages.clear();
		this->m_pendingBytes = 0U;
		this->m_hasPending.store(false, std::memory_order_release);
	}

	bool FSharedMemoryTransport::sendChunkBlocking(const uint8_t *data, uint32_t len, const std::chrono::steady_clock::time_point &deadline)
	{
		uint32_t spinCount = 0U;
		while (this->m_open.load(std::memory_order_acquire) &&
			   !this->m_cancelled.load(std::memory_order_acquire))
		{
			if (this->m_server == nullptr || !this->m_server->isOpen())
			{
				return false;
			}
			if (this->m_server->sendBinaryMsg(data, len))
			{
				return true;
			}
			if (std::chrono::steady_clock::now() >= deadline)
			{
				return false;
			}
			/** 活跃消费场景先短促 yield 避免 1ms 睡眠惩罚，持续繁忙再休眠降低 CPU 占用 */
			if (spinCount < kSpinYieldCount)
			{
				++spinCount;
				std::this_thread::yield();
			}
			else
			{
				if (!this->m_server->waitForReplyWritable(1U))
				{
#ifndef __EMSCRIPTEN__
					nanotime_sleep(kSendRetrySleepNs);
#endif
				}
			}
		}
		return false;
	}

	bool FSharedMemoryTransport::send(const uint8_t *data, uint32_t len)
	{
		return this->sendParts(data, len, nullptr, 0U);
	}

	bool FSharedMemoryTransport::sendParts(const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen)
	{
		if (head == nullptr || headLen == 0U || (bodyLen > 0U && body == nullptr))
		{
			return false;
		}
		if (headLen > UINT32_MAX - bodyLen)
		{
			return false;
		}
		const uint32_t totalLen = headLen + bodyLen;

		/** 无锁快路径：待发队列为空且单槽可容纳时直写回复槽，跳过 recursive_mutex 开销 */
		if (this->m_server != nullptr &&
			this->m_open.load(std::memory_order_acquire) &&
			!this->m_cancelled.load(std::memory_order_acquire) &&
			!this->m_hasPending.load(std::memory_order_acquire) &&
			totalLen <= this->m_server->maxChunkBytes() &&
			this->m_server->isOpen() &&
			this->m_server->sendBinaryParts(head, headLen, body, bodyLen))
		{
			return true;
		}

		std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
		if (this->m_server == nullptr || !this->m_open.load(std::memory_order_acquire) ||
			this->m_cancelled.load(std::memory_order_acquire) || !this->m_server->isOpen())
		{
			return false;
		}

		/** 单槽可容纳的消息：优先两段直写回复槽，槽位忙时入队等待 poll() 异步刷新 */
		const uint32_t chunkLimit = this->m_server->maxChunkBytes();
		if (totalLen <= chunkLimit)
		{
			if (this->m_pendingMessages.empty() && this->m_server->sendBinaryParts(head, headLen, body, bodyLen))
			{
				return true;
			}
			if (this->m_pendingBytes + totalLen > kMaxPendingBytes)
			{
				return false;
			}
			std::vector<uint8_t> queued(totalLen);
			std::memcpy(queued.data(), head, headLen);
			if (bodyLen > 0U)
			{
				std::memcpy(queued.data() + headLen, body, bodyLen);
			}
			this->m_pendingMessages.push_back(std::move(queued));
			this->m_pendingBytes += totalLen;
			this->m_hasPending.store(true, std::memory_order_release);
			return true;
		}

		/** 超过单槽容量（> chunkLimit）：先刷空待发队列保证 FIFO 顺序，再分片阻塞发送（总超时 2 秒） */
		const auto deadline = std::chrono::steady_clock::now() + kBlockingSendTimeout;
		while (!this->m_pendingMessages.empty())
		{
			const auto &packet = this->m_pendingMessages.front();
			if (!this->sendChunkBlocking(packet.data(), static_cast<uint32_t>(packet.size()), deadline))
			{
				return false;
			}
			this->m_pendingBytes -= packet.size();
			this->m_pendingMessages.pop_front();
			this->m_hasPending.store(!this->m_pendingMessages.empty(), std::memory_order_release);
		}

		/** 超长消息合并一次或仅当有 body 时按视图切分，保持分片边界清晰 */
		const uint8_t *flatData = head;
		std::vector<uint8_t> combined;
		if (bodyLen > 0U)
		{
			combined.resize(totalLen);
			std::memcpy(combined.data(), head, headLen);
			std::memcpy(combined.data() + headLen, body, bodyLen);
			flatData = combined.data();
		}

		uint32_t offset = 0U;
		while (offset < totalLen)
		{
			const uint32_t chunkLen = std::min(chunkLimit, totalLen - offset);
			if (!this->sendChunkBlocking(flatData + offset, chunkLen, deadline))
			{
				/** 已写入部分分片后中断，主动关闭通道避免对端字节流错位 */
				if (offset > 0U)
				{
					this->m_cancelled.store(true, std::memory_order_release);
					this->m_open.store(false, std::memory_order_release);
					this->clearPendingLocked();
					if (this->m_server != nullptr)
					{
						this->m_server->close();
					}
				}
				return false;
			}
			offset += chunkLen;
		}
		return true;
	}

	bool FSharedMemoryTransport::poll()
	{
		if (!this->m_open.load(std::memory_order_acquire) || this->m_server == nullptr)
		{
			return false;
		}

		const bool hasPending = this->m_hasPending.load(std::memory_order_acquire);
		/** 无锁快路径：既无待发消息也无可读请求槽时直接返回，降低微秒级轮询开销 */
		if (!hasPending && !this->m_server->hasReadableData())
		{
			return false;
		}

		bool hasActivity = false;
		/** 仅在存在待发队列时才加锁刷新，常态下 poll() 零锁开销 */
		if (hasPending)
		{
			std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
			if (!this->m_open.load(std::memory_order_acquire))
			{
				return false;
			}
			if (this->m_cancelled.load(std::memory_order_acquire))
			{
				this->clearPendingLocked();
			}
			else if (!this->m_pendingMessages.empty())
			{
				const auto &packet = this->m_pendingMessages.front();
				if (this->m_server->sendBinaryMsg(packet.data(), static_cast<uint32_t>(packet.size())))
				{
					this->m_pendingBytes -= packet.size();
					this->m_pendingMessages.pop_front();
					this->m_hasPending.store(!this->m_pendingMessages.empty(), std::memory_order_release);
					hasActivity = true;
				}
			}
		}

		if (this->m_server->poll())
		{
			hasActivity = true;
		}
		if (!this->m_server->isOpen())
		{
			std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
			this->m_open.store(false, std::memory_order_release);
			this->m_cancelled.store(true, std::memory_order_release);
			this->clearPendingLocked();
		}
		return hasActivity;
	}

	bool FSharedMemoryTransport::isOpen() const
	{
		return this->m_open.load(std::memory_order_acquire);
	}

	bool FSharedMemoryTransport::hasReadableData() const
	{
		return this->m_open.load(std::memory_order_acquire) &&
			   this->m_server != nullptr &&
			   this->m_server->hasReadableData();
	}

	void FSharedMemoryTransport::setRequestWaiting(bool waiting)
	{
		if (this->m_open.load(std::memory_order_acquire) && this->m_server != nullptr)
		{
			this->m_server->setRequestWaiting(waiting);
		}
	}

	bool FSharedMemoryTransport::waitForRequest()
	{
		if (!this->m_open.load(std::memory_order_acquire) || this->m_server == nullptr)
		{
			return false;
		}
		return this->m_server->waitForRequest() && this->m_open.load(std::memory_order_acquire);
	}

	void FSharedMemoryTransport::wakeRequestWaiter()
	{
		if (this->m_server != nullptr)
		{
			this->m_server->wakeRequestWaiter();
		}
	}

	void FSharedMemoryTransport::cancelSends()
	{
		/** 无锁原子置位唤醒阻塞中的 send()，避免在回调重入 sync() 时与后台断线线程死锁 */
		this->m_cancelled.store(true, std::memory_order_release);
	}

	void FSharedMemoryTransport::close()
	{
		/** 先原子置位唤醒阻塞中的 send()，再加锁释放底层映射 */
		this->m_open.store(false, std::memory_order_release);
		this->m_cancelled.store(true, std::memory_order_release);
		std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
		this->clearPendingLocked();
		if (this->m_server != nullptr)
		{
			this->m_server->close();
		}
	}

	void FSharedMemoryTransport::setRecvCallback(FSharedMemoryServer::FRecvCallback callback, void *userData)
	{
		std::lock_guard<std::recursive_mutex> lock(this->m_mutex);
		if (this->m_server != nullptr)
		{
			this->m_server->setRecvCallback(callback, userData);
		}
	}
} // namespace runtime
