#ifndef FSHARED_MEMORY_SERVER_H
#define FSHARED_MEMORY_SERVER_H

#include "envelope.h"
#include "protocol/wire-limits.h"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace rapidlink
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

		FSharedMemoryServer() : m_headerSize(envelope_header_size(0U))
		{
			this->m_dataBuffer.reserve(4096U);
		}

		virtual ~FSharedMemoryServer() = default;

#ifndef __EMSCRIPTEN__
		/** 由当前平台的实现文件提供原生共享内存服务 */
		static std::unique_ptr<FSharedMemoryServer> createNative();
#endif

		/** 握手与操作系统使用同一个映射名，WASM 直接使用槽位 */
		const std::string &mappingName() const { return this->m_mappingName; }

		/** 设置协商后的 Envelope 协议版本并缓存对应头部长度 */
		bool setEnvelopeVersion(uint32_t version)
		{
			const uint32_t headerSize = envelope_header_size(version);
			if (headerSize == 0U || headerSize >= kMaxWireFrameBytes)
			{
				return false;
			}
			this->m_headerSize = headerSize;
			return true;
		}

		virtual bool listen(const uint32_t &client) = 0;
		virtual bool poll() = 0;
		virtual bool hasReadableData() const = 0;
		virtual void setRequestWaiting(bool waiting) = 0;
		virtual bool waitForRequest() = 0;
		virtual void wakeRequestWaiter() = 0;
		/** Native 复用请求事件通知回复槽可写。WASM 通过 waitForWake 的待发掩码处理。 */
		virtual void notifyWhenReplyWritable() {}
		virtual bool isOpen() const = 0;
		virtual void close() = 0;

		/** 单个分片最多来自两段连续视图，槽位忙时不写入任何字节。 */
		virtual bool sendBinaryParts(const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen) = 0;

		virtual uint32_t maxChunkBytes() const
		{
			return kSharedMemoryChunkBytes;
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

	private:
		/** 帧头之后的负载按默认分配对齐，存储由调用方持有以支持重入。 */
		uint8_t *prepareFrame(std::vector<uint8_t> &storage, uint32_t len) const
		{
#if defined(__STDCPP_DEFAULT_NEW_ALIGNMENT__)
			const size_t alignment = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
#else
			const size_t alignment = alignof(std::max_align_t);
#endif
			storage.resize(len + alignment - 1U);
			const uintptr_t body = reinterpret_cast<uintptr_t>(storage.data()) + this->m_headerSize;
			return storage.data() + (alignment - body % alignment) % alignment;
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

			uint8_t *frame = this->prepareFrame(storage, len);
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

			uint8_t *frame = this->prepareFrame(storage, maxLen);

			const int32_t bytesRead = readInto(frame, maxLen);
			const bool ok = bytesRead > 0 ? this->dispatchChunk(frame, static_cast<uint32_t>(bytesRead)) : false;
			storage.swap(this->m_chunkStorage);
			return ok;
		}

		bool dispatchChunk(const uint8_t *data, uint32_t len)
		{
			const uint32_t headerSize = this->m_headerSize;
			if (headerSize == 0U || headerSize >= kMaxWireFrameBytes)
			{
				this->markFaulted();
				return false;
			}
			const uint32_t maxPayloadLen = kMaxWireFrameBytes - headerSize;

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

		std::string m_mappingName;
		uint32_t m_headerSize = 0U;
		std::atomic_bool m_faulted{false};
		std::vector<uint8_t> m_dataBuffer;
		std::vector<uint8_t> m_chunkStorage;
		FRecvCallback m_recvCallback = nullptr;
		void *m_recvUserData = nullptr;
	};
} // namespace rapidlink

#endif
