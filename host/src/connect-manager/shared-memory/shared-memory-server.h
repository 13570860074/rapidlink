#ifndef FSHARED_MEMORY_SERVER_H
#define FSHARED_MEMORY_SERVER_H

#include "envelope.h"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace runtime
{

	/**
	 * 共享内存服务端基类。
	 *
	 * 约定双向单槽布局（request: 客户端写/服务端读；reply: 服务端写/客户端读），
	 * 统一封装强类型回调派发、槽位安全归还、流式粘包/拆包和重入保护。
	 */
	class FSharedMemoryServer
	{
	public:
		typedef void (*FRecvCallback)(void *userData, const uint8_t *data, uint32_t len);

		/** 跨进程共享内存缓存行对齐字节数（覆盖 Apple Silicon 128B 与 x86 64B，防伪共享） */
		static constexpr size_t kCacheLineBytes = 128U;

		/** 单个请求/回复槽位的最大载荷字节数（须与客户端严格一致） */
		static constexpr uint32_t kChunkCapacity = 1024U * 1024U;

		/** 接收方向允许重组的最大单条消息字节数（兼容 > 1 MiB 分片传输，同时防异常包头耗尽内存） */
		static constexpr uint32_t kMaxMessageBytes = 64U * 1024U * 1024U;

		FSharedMemoryServer() : m_headerSize(envelope_header_size(0U))
		{
			this->m_dataBuffer.reserve(4096U);
		}

		virtual ~FSharedMemoryServer() = default;

		/** 设置协商后的 Envelope 协议版本并缓存对应头部长度 */
		bool setEnvelopeVersion(uint32_t version)
		{
			const uint32_t headerSize = envelope_header_size(version);
			if (headerSize == 0U || headerSize >= kMaxMessageBytes)
			{
				return false;
			}
			this->m_envelopeVersion = version;
			this->m_headerSize = headerSize;
			return true;
		}

		virtual bool listen(const uint32_t &client) = 0;
		virtual bool poll() = 0;
		virtual bool hasReadableData() const = 0;
		virtual void setRequestWaiting(bool waiting) = 0;
		virtual bool waitForRequest() = 0;
		virtual void wakeRequestWaiter() = 0;
		virtual bool isOpen() const = 0;
		virtual void close() = 0;
		virtual bool sendBinaryMsg(const uint8_t *data, uint32_t len) = 0;

		virtual bool sendBinaryParts(const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen)
		{
			if (body == nullptr || bodyLen == 0U)
			{
				return this->sendBinaryMsg(head, headLen);
			}
			if (head == nullptr || headLen == 0U || headLen > kChunkCapacity || bodyLen > kChunkCapacity - headLen)
			{
				return false;
			}
			const uint32_t totalLen = headLen + bodyLen;
			if (totalLen <= 4096U)
			{
				uint8_t stackBuf[4096U];
				std::memcpy(stackBuf, head, headLen);
				std::memcpy(stackBuf + headLen, body, bodyLen);
				return this->sendBinaryMsg(stackBuf, totalLen);
			}
			std::vector<uint8_t> combined(totalLen);
			std::memcpy(combined.data(), head, headLen);
			std::memcpy(combined.data() + headLen, body, bodyLen);
			return this->sendBinaryMsg(combined.data(), totalLen);
		}

		virtual uint32_t maxChunkBytes() const
		{
			return kChunkCapacity;
		}

		virtual bool waitForReplyWritable(uint32_t /*timeoutMs*/)
		{
			return false;
		}

		/** 注册强类型二进制消息接收回调（零动态容器查找开销） */
		void setRecvCallback(FRecvCallback callback, void *userData)
		{
			this->m_recvCallback = callback;
			this->m_recvUserData = userData;
		}

	protected:
		template <typename ReleaseSlot>
		bool consumeChunk(const uint8_t *data, uint32_t len, ReleaseSlot releaseSlot)
		{
			if (len <= 4096U && (this->m_headerSize & 15U) == 0U)
			{
				alignas(16) uint8_t stackFrame[4096U];
				std::memcpy(stackFrame, data, len);
				releaseSlot();
				return this->dispatchChunk(stackFrame, len);
			}

			std::vector<uint8_t> storage;
			storage.swap(this->m_chunkStorage);

#if defined(__STDCPP_DEFAULT_NEW_ALIGNMENT__)
			const size_t alignment = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
#else
			const size_t alignment = alignof(std::max_align_t);
#endif
			storage.resize(len + alignment - 1U);
			const uintptr_t body = reinterpret_cast<uintptr_t>(storage.data()) + this->m_headerSize;
			const size_t padding = (alignment - body % alignment) % alignment;
			uint8_t *frame = storage.data() + padding;
			std::memcpy(frame, data, len);

			releaseSlot();

			const bool ok = this->dispatchChunk(frame, len);
			storage.swap(this->m_chunkStorage);
			return ok;
		}

		template <typename ReadInto>
		bool consumeChunkInPlace(uint32_t maxLen, ReadInto readInto)
		{
			std::vector<uint8_t> storage;
			storage.swap(this->m_chunkStorage);

#if defined(__STDCPP_DEFAULT_NEW_ALIGNMENT__)
			const size_t alignment = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
#else
			const size_t alignment = alignof(std::max_align_t);
#endif
			storage.resize(maxLen + alignment - 1U);
			const uintptr_t body = reinterpret_cast<uintptr_t>(storage.data()) + this->m_headerSize;
			const size_t padding = (alignment - body % alignment) % alignment;
			uint8_t *frame = storage.data() + padding;

			const int32_t bytesRead = readInto(frame, maxLen);
			const bool ok = bytesRead > 0 ? this->dispatchChunk(frame, static_cast<uint32_t>(bytesRead)) : false;
			storage.swap(this->m_chunkStorage);
			return ok;
		}

		bool dispatchChunk(const uint8_t *data, uint32_t len)
		{
			const uint32_t headerSize = this->m_headerSize;
			if (headerSize == 0U || headerSize >= kMaxMessageBytes)
			{
				this->markFaulted();
				return false;
			}
			const uint32_t maxPayloadLen = kMaxMessageBytes - headerSize;

			if (this->m_dataBuffer.empty() && len >= headerSize)
			{
				const uint32_t payloadLen = envelope_payload_len(data, len);
				if (payloadLen <= maxPayloadLen && payloadLen == len - headerSize)
				{
					if (this->m_recvCallback != nullptr)
					{
						this->m_recvCallback(this->m_recvUserData, data, len);
					}
					return true;
				}
			}

			this->m_dataBuffer.insert(this->m_dataBuffer.end(), data, data + len);
			std::vector<std::vector<uint8_t>> messages;
			size_t offset = 0U;
			while (this->m_dataBuffer.size() - offset >= headerSize)
			{
				const size_t available = this->m_dataBuffer.size() - offset;
				const uint8_t *header = this->m_dataBuffer.data() + offset;
				const uint32_t payloadLen = envelope_payload_len(header, static_cast<uint32_t>(available));
				if (payloadLen > maxPayloadLen)
				{
					this->m_dataBuffer.clear();
					this->markFaulted();
					return false;
				}
				const size_t frameLen = static_cast<size_t>(headerSize) + payloadLen;
				if (available < frameLen)
				{
					break;
				}
				messages.emplace_back(header, header + frameLen);
				offset += frameLen;
			}
			if (offset > 0U)
			{
				this->m_dataBuffer.erase(this->m_dataBuffer.begin(), this->m_dataBuffer.begin() + offset);
			}
			if (this->m_recvCallback != nullptr)
			{
				for (const auto &message : messages)
				{
					this->m_recvCallback(this->m_recvUserData, message.data(), static_cast<uint32_t>(message.size()));
				}
			}
			return true;
		}

		void markFaulted()
		{
			this->m_faulted.store(true, std::memory_order_release);
			this->wakeRequestWaiter();
		}

		uint32_t m_envelopeVersion = 0U;
		uint32_t m_headerSize = 0U;
		std::atomic_bool m_faulted{false};
		std::vector<uint8_t> m_dataBuffer;
		std::vector<uint8_t> m_chunkStorage;
		FRecvCallback m_recvCallback = nullptr;
		void *m_recvUserData = nullptr;
	};
} // namespace runtime

#endif
