#include "host-fast-channel.h"
#include "application/application.h"
#include "event-manager/event-manager.h"
#include "runtime-api/runtime-internal.h"
#include "system-manager/system-manager.h"
#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>
#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
#elif defined(__i386__) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace rapidlink
{

	namespace
	{
		/** 突发自旋探测时的轻量 CPU 让步提示，避免 1us 固定休眠粒度惩罚 */
		inline void cpuPause()
		{
#if defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__)
			_mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
			__asm__ volatile("yield" ::: "memory");
#else
			std::this_thread::yield();
#endif
		}

		/** 停止单个客户端通道：取消发送、唤醒监听线程退出并释放底层映射 */
		void stopClient(FHostFastChannelClient &client)
		{
			client.connected.store(false, std::memory_order_release);
			client.active.store(false, std::memory_order_release);
			if (client.transport != nullptr)
			{
				client.transport->cancelSends();
				client.transport->wakeRequestWaiter();
			}
			if (client.wakeThread.joinable())
			{
				client.wakeThread.join();
			}
			if (client.transport != nullptr)
			{
				client.transport->close();
			}
		}
	}

	FHostFastChannel::FHostFastChannel() : m_mainThreadId(std::this_thread::get_id()), m_closing(false) {}
	FHostFastChannel::~FHostFastChannel() { this->close(); }

	void FHostFastChannel::refreshSingleClientCacheLocked()
	{
		this->m_singleClient = (this->m_clients != nullptr && this->m_clients->size() == 1U)
								   ? (*this->m_clients)[0].get()
								   : nullptr;
	}

	FHostFastChannel::Clients &FHostFastChannel::clientsForUpdate()
	{
		if (this->m_clients.use_count() != 1)
		{
			this->m_clients = std::make_shared<Clients>(*this->m_clients);
		}
		return *this->m_clients;
	}

	bool FHostFastChannel::prepare(unsigned int clientId, uint32_t envelopeVersion, std::string &channelName)
	{
		channelName.clear();
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			if (this->m_closing.load(std::memory_order_acquire))
			{
				return false;
			}
			for (const auto &client : *this->m_clients)
			{
				if (client->clientId == clientId && client->connected.load(std::memory_order_acquire))
				{
					/** 同一客户端不重复创建映射，直接复用当前通道名称 */
					channelName = client->transport->mappingName();
					return true;
				}
			}
		}

		auto client = std::shared_ptr<FHostFastChannelClient>(new FHostFastChannelClient());
		client->service = this;
		client->clientId = clientId;
		client->transport.reset(new FSharedMemoryTransport(FSharedMemoryServer::createNative()));
		if (!client->transport->listen(clientId, envelopeVersion))
		{
			return false;
		}

		/** 写入握手通道名称，供客户端打开映射后核对确认通道就绪 */
		const std::string name = client->transport->mappingName();
		if (!client->transport->send(reinterpret_cast<const uint8_t *>(name.data()), static_cast<uint32_t>(name.size())))
		{
			return false;
		}
		client->transport->setRecvCallback(&FHostFastChannel::onRecvBinaryMsg, client.get());

		/** 初始开启服务端休眠门控，启动跨进程唤醒监听线程（空闲 0% CPU，有请求 ~15us 唤醒主线程） */
		client->transport->setRequestWaiting(true);
		FHostFastChannelClient *rawClient = client.get();
		client->wakeThread = std::thread([this, rawClient]()
										 {
		while (!this->m_closing.load(std::memory_order_acquire) &&
			   rawClient->connected.load(std::memory_order_acquire) &&
			   rawClient->transport->waitForRequest())
		{
			if (this->m_closing.load(std::memory_order_acquire) ||
				!rawClient->connected.load(std::memory_order_acquire))
			{
				break;
			}
			pApplication->systemManager()->threadDispatchService()->post(onPollDispatch, this);
		} });

		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			if (this->m_closing.load(std::memory_order_acquire))
			{
				client->connected.store(false, std::memory_order_release);
				client->transport->wakeRequestWaiter();
				if (client->wakeThread.joinable())
				{
					client->wakeThread.join();
				}
				return false;
			}
			this->clientsForUpdate().push_back(std::move(client));
			this->refreshSingleClientCacheLocked();
			this->m_hasClients.store(true, std::memory_order_release);
		}
		channelName = name;
		return true;
	}

	bool FHostFastChannel::activate(unsigned int clientId)
	{
		std::lock_guard<std::mutex> lock(this->m_mutex);
		for (const auto &client : *this->m_clients)
		{
			if (client->clientId == clientId &&
				client->connected.load(std::memory_order_acquire) &&
				client->transport->isOpen())
			{
				client->active.store(true, std::memory_order_release);
				return true;
			}
		}
		return false;
	}

	void FHostFastChannel::close(unsigned int clientId)
	{
		if (this->m_closing.load(std::memory_order_acquire))
		{
			return;
		}

		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			for (const auto &client : *this->m_clients)
			{
				if (client->clientId == clientId)
				{
					client->connected.store(false, std::memory_order_release);
					client->active.store(false, std::memory_order_release);
					/** 这里只置位取消发送。监听线程的唤醒、回收和句柄释放统一由主线程 stopClient 完成。 */
					client->transport->cancelSends();
				}
			}
			this->m_closeClients.push_back(clientId);
			this->m_hasClientChanges.store(true, std::memory_order_release);
		}

		pApplication->systemManager()->threadDispatchService()->post(onPollDispatch, this);
	}

	FHostFastChannel::SendResult FHostFastChannel::trySendParts(
		unsigned int clientId, const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen)
	{
		/** 主线程单客户端无锁快路径：跳过 m_mutex 与 shared_ptr 原子引用计数 */
		if (std::this_thread::get_id() == this->m_mainThreadId)
		{
			FHostFastChannelClient *single = this->m_singleClient;
			if (single != nullptr && single->clientId == clientId)
			{
				if (!single->connected.load(std::memory_order_acquire) ||
					!single->active.load(std::memory_order_acquire) ||
					!single->transport->isOpen())
				{
					return SendResult::Inactive;
				}
				const bool sent = single->transport->sendParts(head, headLen, body, bodyLen);
				if (single->transport->hasDeferredInbound())
				{
					pApplication->systemManager()->threadDispatchService()->post(onPollDispatch, this);
				}
				return sent ? SendResult::Sent : SendResult::Failed;
			}
		}

		std::shared_ptr<FHostFastChannelClient> target;
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			for (const auto &client : *this->m_clients)
			{
				if (client->clientId == clientId &&
					client->connected.load(std::memory_order_acquire) &&
					client->active.load(std::memory_order_acquire) &&
					client->transport->isOpen())
				{
					target = client;
					break;
				}
			}
		}
		if (target == nullptr)
		{
			return SendResult::Inactive;
		}
		/** 释放 m_mutex 后再调用 transport->sendParts，避免大包阻塞发送期间锁死 close() 或其他客户端 */
		const bool sent = target->transport->sendParts(head, headLen, body, bodyLen);
		if (target->transport->hasDeferredInbound())
		{
			pApplication->systemManager()->threadDispatchService()->post(onPollDispatch, this);
		}
		return sent ? SendResult::Sent : SendResult::Failed;
	}

	void FHostFastChannel::handleSharedMemoryMessage(FHostFastChannelClient &client, const uint8_t *data, uint32_t len)
	{
		/** connected / active 均为原子量，无需加锁检查 */
		if (!client.connected.load(std::memory_order_acquire) || !client.active.load(std::memory_order_acquire))
		{
			return;
		}
		pApplication->eventManager()->_emit(
			EEventType::kConnect_RecvMsg,
			static_cast<uint32_t>(client.clientId),
			static_cast<const uint8_t *>(data),
			static_cast<uint32_t>(len));
	}

	bool FHostFastChannel::poll()
	{
		if (this->m_closing.load(std::memory_order_acquire))
		{
			return false;
		}
		if (this->m_pollDepth == 0U && this->m_hasClientChanges.load(std::memory_order_acquire))
		{
			this->processPendingCloses();
		}
		if (!this->m_hasClients.load(std::memory_order_acquire))
		{
			return false;
		}

		struct FPollDepthGuard
		{
			FHostFastChannel *self;
			explicit FPollDepthGuard(FHostFastChannel *owner) : self(owner) { ++this->self->m_pollDepth; }
			~FPollDepthGuard()
			{
				--this->self->m_pollDepth;
				if (this->self->m_pollDepth == 0U &&
					!this->self->m_closing.load(std::memory_order_acquire) &&
					this->self->m_hasClientChanges.load(std::memory_order_acquire))
				{
					this->self->processPendingCloses();
				}
			}
		} depthGuard(this);

		/** 单客户端主线程快路径：m_pollDepth > 0 期间不会释放任何客户端，避免每条消息复制 shared_ptr 快照 */
		FHostFastChannelClient *single = this->m_singleClient;
		if (single != nullptr)
		{
			if (!single->connected.load(std::memory_order_acquire) || !single->transport->isOpen())
			{
				return false;
			}
			const bool hadActivity = single->transport->poll();
			if (!single->transport->isOpen())
			{
				single->active.store(false, std::memory_order_release);
			}
			return hadActivity;
		}

		bool hasActivity = false;
		const std::shared_ptr<const Clients> clients = this->m_clients;
		for (const auto &client : *clients)
		{
			if (!client->connected.load(std::memory_order_acquire) || !client->transport->isOpen())
			{
				continue;
			}
			if (client->transport->poll())
			{
				hasActivity = true;
			}
			if (!client->transport->isOpen())
			{
				client->active.store(false, std::memory_order_release);
			}
		}
		return hasActivity;
	}

	bool FHostFastChannel::setClientsRequestWaiting(bool waiting)
	{
		if (!this->m_hasClients.load(std::memory_order_acquire))
		{
			return false;
		}
		FHostFastChannelClient *single = this->m_singleClient;
		if (single != nullptr)
		{
			if (!single->connected.load(std::memory_order_acquire) || !single->transport->isOpen())
			{
				return false;
			}
			single->transport->setRequestWaiting(waiting);
			return waiting && single->transport->hasReadableData();
		}
		bool hasReadable = false;
		const std::shared_ptr<const Clients> clients = this->m_clients;
		for (const auto &client : *clients)
		{
			if (!client->connected.load(std::memory_order_acquire) || !client->transport->isOpen())
			{
				continue;
			}
			client->transport->setRequestWaiting(waiting);
			if (waiting && client->transport->hasReadableData())
			{
				hasReadable = true;
			}
		}
		return hasReadable;
	}

	void FHostFastChannel::beginSyncWait()
	{
		if (this->m_pollDispatchDepth == 0U)
		{
			this->setClientsRequestWaiting(false);
		}
	}

	void FHostFastChannel::endSyncWait()
	{
		if (this->m_pollDispatchDepth == 0U)
		{
			this->resumeRequestNotifications();
		}
	}

	void FHostFastChannel::resumeRequestNotifications()
	{
		if (this->setClientsRequestWaiting(true))
		{
			pApplication->systemManager()->threadDispatchService()->post(onPollDispatch, this);
		}
	}

	void FHostFastChannel::onPollDispatch(void *parameter)
	{
		auto *pointer = static_cast<FHostFastChannel *>(parameter);
		if (pointer == NULL || pointer->m_closing.load(std::memory_order_acquire) || runtime_is_destroy_pending())
		{
			return;
		}
		FRuntimeActiveScope activeScope;
		/** 同步等待自己驱动 poll。每次通知最多处理一轮，及时返回 sync 检查当前层是否已完成。 */
		if (pointer->m_pollDispatchDepth > 0U || runtime_is_in_sync_wait())
		{
			pointer->poll();
			return;
		}
		struct FPollDispatchDepthGuard
		{
			uint32_t &depth;
			explicit FPollDispatchDepthGuard(uint32_t &target) : depth(target) { ++this->depth; }
			~FPollDispatchDepthGuard() { --this->depth; }
		} depthGuard(pointer->m_pollDispatchDepth);

		using Clock = std::chrono::steady_clock;
		const auto budgetEnd = Clock::now() + std::chrono::microseconds(kDispatchBudgetUs);
		/** 进入活跃态，客户端写入新请求时无需额外唤醒。回复槽可写通知独立生效。 */
		pointer->setClientsRequestWaiting(false);
		if (!pointer->poll())
		{
			/** 本轮无消息：重新置位休眠门控并复查一次防丢失唤醒 */
			if (!pointer->setClientsRequestWaiting(true))
			{
				return;
			}
			pointer->setClientsRequestWaiting(false);
			pointer->poll();
		}

		/** 新消息只延长空闲探测窗口。按批采样时间，持续有消息时也会归还主线程。 */
		const auto window = std::chrono::microseconds(kBurstContinueWindowUs);
		auto deadline = budgetEnd;
		bool hadActivity = true;
		while (!pointer->m_closing.load(std::memory_order_acquire) && !runtime_is_destroy_pending())
		{
			// 首条消息本身可能包含耗时的嵌套调用，返回后立即检查一次。
			const auto now = Clock::now();
			if (now >= budgetEnd)
			{
				pointer->resumeRequestNotifications();
				return;
			}
			if (hadActivity)
			{
				deadline = now + window;
				hadActivity = false;
			}
			else if (now >= deadline)
			{
				/** 先挂载唤醒再复查。若已到达则继续本轮，保留原时间预算。 */
				if (!pointer->setClientsRequestWaiting(true))
				{
					return;
				}
				pointer->setClientsRequestWaiting(false);
			}

			for (unsigned i = 0; i < 16U; ++i)
			{
				if (pointer->poll())
				{
					if (runtime_is_destroy_pending())
					{
						return;
					}
					hadActivity = true;
				}
				else
				{
					cpuPause();
				}
			}
		}
	}

	void FHostFastChannel::processPendingCloses()
	{
		std::vector<uint32_t> closes;
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			closes.swap(this->m_closeClients);
			this->m_hasClientChanges.store(false, std::memory_order_relaxed);
		}
		if (closes.empty())
		{
			return;
		}

		Clients toRelease;
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			auto &clients = this->clientsForUpdate();
			for (const auto &client : clients)
			{
				if (std::find(closes.begin(), closes.end(), client->clientId) != closes.end())
				{
					client->connected.store(false, std::memory_order_release);
					client->active.store(false, std::memory_order_release);
					toRelease.push_back(client);
				}
			}
			clients.erase(
				std::remove_if(clients.begin(), clients.end(), [&closes](const std::shared_ptr<FHostFastChannelClient> &client)
							   { return std::find(closes.begin(), closes.end(), client->clientId) != closes.end(); }),
				clients.end());
			this->refreshSingleClientCacheLocked();
			this->m_hasClients.store(!clients.empty(), std::memory_order_release);
		}
		/** 锁外等待唤醒线程退出后再关闭底层映射 */
		for (const auto &client : toRelease)
		{
			stopClient(*client);
		}
	}

	void FHostFastChannel::onRecvBinaryMsg(void *userData, const uint8_t *data, uint32_t len)
	{
		FHostFastChannelClient *pointer = static_cast<FHostFastChannelClient *>(userData);
		pointer->service->handleSharedMemoryMessage(*pointer, data, len);
	}

	void FHostFastChannel::close()
	{
		this->m_closing.store(true, std::memory_order_release);

		Clients toClose;
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			toClose = *this->m_clients;
			this->clientsForUpdate().clear();
			this->refreshSingleClientCacheLocked();
			this->m_closeClients.clear();
			this->m_hasClients.store(false, std::memory_order_release);
			this->m_hasClientChanges.store(false, std::memory_order_release);
		}
		for (const auto &client : toClose)
		{
			stopClient(*client);
		}
	}
} // namespace rapidlink
