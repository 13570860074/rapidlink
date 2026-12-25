#include "host-fast-channel.h"
#include "application/application.h"
#include "system-manager/system-manager.h"
#include "task-manager/task-manager.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>
#include <utility>
#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
#elif defined(__i386__) || defined(__x86_64__)
#include <emmintrin.h>
#endif
#ifdef _WIN32
#include "shared-memory/windows-shared-memory-server.h"
#else
#include <unistd.h>
#include "shared-memory/posix-shared-memory-server.h"
#endif

namespace runtime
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

		/** 按当前编译平台创建对应的共享内存服务端实现 */
		std::unique_ptr<FSharedMemoryServer> createPlatformSharedMemoryServer()
		{
#ifdef _WIN32
			return std::unique_ptr<FSharedMemoryServer>(new FWindowsSharedMemoryServer());
#else
			return std::unique_ptr<FSharedMemoryServer>(new FPosixSharedMemoryServer());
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

	FHostFastChannel::FHostFastChannel() : m_pollTimerId(0U), m_closing(false) {}
	FHostFastChannel::~FHostFastChannel() { this->close(); }

	std::string FHostFastChannel::channelName(unsigned int clientId)
	{
		char name[128] = {};
#ifdef _WIN32
		std::snprintf(name, sizeof(name), "Local\\RapidLink.Runtime.SharedMemory.%lu.%u",
					  static_cast<unsigned long>(::GetCurrentProcessId()), clientId);
#else
		std::snprintf(name, sizeof(name), "/rpl.shm.%u.%u", static_cast<unsigned int>(::getpid()), clientId);
#endif
		return name;
	}

	void FHostFastChannel::onInit()
	{
		this->m_mainThreadId = std::this_thread::get_id();
		this->m_closing.store(false, std::memory_order_release);
		if (this->m_pollTimerId == 0U)
		{
			this->m_pollTimerId = pApplication->systemManager()->timehubService()->setInterval(
				onPollTimer, this, kPollIntervalMs);
		}
	}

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
					channelName = FHostFastChannel::channelName(clientId);
					return true;
				}
			}
		}

		auto client = std::shared_ptr<FHostFastChannelClient>(new FHostFastChannelClient());
		client->service = this;
		client->clientId = clientId;
		client->transport.reset(new FSharedMemoryTransport(createPlatformSharedMemoryServer()));
		if (!client->transport->listen(clientId, envelopeVersion))
		{
			return false;
		}

		/** 写入握手通道名称，供客户端打开映射后核对确认通道就绪 */
		const std::string name = FHostFastChannel::channelName(clientId);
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
			if (pApplication != NULL)
			{
				if (pApplication->taskManager() != NULL && pApplication->taskManager()->isInSyncWait())
				{
					pApplication->taskManager()->notifySyncWaiters();
				}
				if (pApplication->systemManager() != NULL &&
					pApplication->systemManager()->threadDispatchService() != NULL)
				{
					pApplication->systemManager()->threadDispatchService()->post(onPollTimer, this);
				}
			}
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

		std::vector<std::shared_ptr<FHostFastChannelClient>> targets;
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			for (const auto &client : *this->m_clients)
			{
				if (client->clientId == clientId)
				{
					client->connected.store(false, std::memory_order_release);
					client->active.store(false, std::memory_order_release);
					targets.push_back(client);
				}
			}
			this->m_closeClients.push_back(clientId);
			this->m_hasClientChanges.store(true, std::memory_order_release);
		}

		/** 锁外取消发送并唤醒监听线程，第一时间退出阻塞发送与等待 */
		for (const auto &client : targets)
		{
			client->transport->cancelSends();
			client->transport->wakeRequestWaiter();
		}
		if (pApplication != NULL && pApplication->systemManager() != NULL &&
			pApplication->systemManager()->threadDispatchService() != NULL)
		{
			pApplication->systemManager()->threadDispatchService()->post(onPollTimer, this);
		}
	}

	FHostFastChannel::SendResult FHostFastChannel::trySend(unsigned int clientId, const uint8_t *data, uint32_t len)
	{
		return this->trySendParts(clientId, data, len, nullptr, 0U);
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
				return single->transport->sendParts(head, headLen, body, bodyLen) ? SendResult::Sent : SendResult::Failed;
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
		return target->transport->sendParts(head, headLen, body, bodyLen) ? SendResult::Sent : SendResult::Failed;
	}

	void FHostFastChannel::handleSharedMemoryMessage(FHostFastChannelClient &client, const uint8_t *data, uint32_t len)
	{
		/** connected / active 均为原子量，无需加锁检查 */
		if (!client.connected.load(std::memory_order_acquire) || !client.active.load(std::memory_order_acquire))
		{
			return;
		}
		if (pApplication != NULL && pApplication->taskManager() != NULL)
		{
			pApplication->taskManager()->onClientMessage(client.clientId, data, len);
		}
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
		if (this->m_pollTimerDepth == 0U)
		{
			this->setClientsRequestWaiting(false);
		}
	}

	void FHostFastChannel::endSyncWait()
	{
		if (this->m_pollTimerDepth == 0U && this->setClientsRequestWaiting(true))
		{
			if (pApplication != NULL)
			{
				if (pApplication->taskManager() != NULL && pApplication->taskManager()->isInSyncWait())
				{
					pApplication->taskManager()->notifySyncWaiters();
				}
				if (pApplication->systemManager() != NULL &&
					pApplication->systemManager()->threadDispatchService() != NULL)
				{
					pApplication->systemManager()->threadDispatchService()->post(onPollTimer, this);
				}
			}
		}
	}

	void FHostFastChannel::onPollTimer(void *parameter)
	{
		auto *pointer = static_cast<FHostFastChannel *>(parameter);
		if (pointer == NULL || pointer->m_closing.load(std::memory_order_acquire))
		{
			return;
		}
		if (pointer->m_pollTimerDepth > 0U)
		{
			pointer->poll();
			return;
		}
		struct FPollTimerDepthGuard
		{
			uint32_t &depth;
			explicit FPollTimerDepthGuard(uint32_t &target) : depth(target) { ++this->depth; }
			~FPollTimerDepthGuard() { --this->depth; }
		} depthGuard(pointer->m_pollTimerDepth);

		/** 进入活跃态：清零休眠门控位，高频连发期间客户端零系统调用 */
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

		/**
		 * 突发续期探测循环：
		 * 1. 在 kBurstContinueWindowUs 窗口内细粒度自旋探测，有新消息立即处理；
		 *    仅在空转或累计消费 32 帧后刷新 deadline，避免每条消息调用 steady_clock::now()；
		 * 2. 窗口到期前先置位 requestWaiting = 1 并复查槽位（Futex Dekker 模式），
		 *    若复查期间有新消息到达则立刻清零门控继续处理，否则交还主线程进入 0% CPU 休眠。
		 */
		const auto window = std::chrono::microseconds(kBurstContinueWindowUs);
		while (!pointer->m_closing.load(std::memory_order_acquire))
		{
			auto deadline = std::chrono::steady_clock::now() + window;
			uint32_t idleSpins = 0U;
			uint32_t busyCount = 0U;
			bool deadlineDirty = false;
			while (!pointer->m_closing.load(std::memory_order_acquire))
			{
				if (pointer->poll())
				{
					idleSpins = 0U;
					deadlineDirty = true;
					if ((++busyCount & 0x1FU) == 0U)
					{
						deadline = std::chrono::steady_clock::now() + window;
						deadlineDirty = false;
					}
					continue;
				}
				cpuPause();
				if ((++idleSpins & 0x0FU) == 0U)
				{
					const auto now = std::chrono::steady_clock::now();
					if (deadlineDirty)
					{
						deadline = now + window;
						deadlineDirty = false;
					}
					else if (now >= deadline)
					{
						break;
					}
				}
			}

			/** 准备休眠：先置位 requestWaiting = 1，再复查槽位确保不丢失唤醒 */
			if (!pointer->setClientsRequestWaiting(true))
			{
				break;
			}
			pointer->setClientsRequestWaiting(false);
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
		if (pointer != NULL && pointer->service != NULL)
		{
			pointer->service->handleSharedMemoryMessage(*pointer, data, len);
		}
	}

	void FHostFastChannel::close()
	{
		this->m_closing.store(true, std::memory_order_release);
		if (this->m_pollTimerId != 0U && pApplication != NULL && pApplication->systemManager() != NULL &&
			pApplication->systemManager()->timehubService() != NULL)
		{
			pApplication->systemManager()->timehubService()->clearInterval(this->m_pollTimerId);
			this->m_pollTimerId = 0U;
		}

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
} // namespace runtime
