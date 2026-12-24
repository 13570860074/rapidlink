#include "host-connect-service.h"
#include "FHostRegistry.h"
#include "application/application.h"
#include "connect-manager.h"
#include "envelope.h"
#include "event-manager/event-manager.h"
#include "runtime-sdk.h"
#include "task-manager/core/init-client-task.h"
#include "task-manager/core/init-host-task.h"
#include "task-manager/task-manager.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#ifdef __EMSCRIPTEN__
#include "shared-memory/wasm-shared-memory-server.h"
#else
#include "host-fast-channel/host-fast-channel.h"
#include "websocket/websocket-server.h"
#include <thread>
#endif

namespace runtime
{

	FHostConnectService::FHostConnectService()
	{
#ifndef __EMSCRIPTEN__
		this->m_webSocketServer = NULL;
		this->m_fastChannel = NULL;
		this->m_bStopThread.store(false);
		this->m_startupComplete = false;
#endif
	}

	FHostConnectService::~FHostConnectService()
	{
#ifdef __EMSCRIPTEN__
		auto slots = std::move(this->m_wasmSlots);
		this->m_wasmSlots.clear();
		for (auto &slot : slots)
		{
			if (slot && slot->transport)
			{
				slot->transport->cancelSends();
				slot->transport->close();
			}
		}
#else
		this->m_bStopThread.store(true, std::memory_order_release);
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			if (this->m_webSocketServer != NULL)
			{
				this->m_webSocketServer->close();
			}
		}
		if (this->m_thread.joinable() && this->m_thread.get_id() != std::this_thread::get_id())
		{
			this->m_thread.join();
		}
		if (this->m_fastChannel != NULL)
		{
			delete this->m_fastChannel;
			this->m_fastChannel = NULL;
		}
#endif
	}

	void FHostConnectService::onInit()
	{
#ifndef __EMSCRIPTEN__
		this->m_fastChannel = new FHostFastChannel();
		this->m_fastChannel->onInit();
		this->m_bStopThread.store(false, std::memory_order_release);
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			this->m_startupComplete = false;
		}
		this->m_thread = std::thread(FHostConnectService::onCreateThread, this);

		std::unique_lock<std::mutex> lock(this->m_mutex);
		this->m_readyCv.wait_for(lock, std::chrono::milliseconds(2000), [this]()
								 { return this->m_startupComplete || this->m_bStopThread.load(std::memory_order_acquire); });
#endif
	}

#ifdef __EMSCRIPTEN__
	void FHostConnectService::onWasmSlotRecv(void *userData, const uint8_t *data, uint32_t len)
	{
		FWasmSlot *slot = static_cast<FWasmSlot *>(userData);
		if (slot != NULL && slot->service != NULL)
		{
			slot->service->handleRecvBinaryMsg(slot->clientId, data, len);
		}
	}

	bool FHostConnectService::reconcileWasmSlots()
	{
		if (!FWasmSabHub::ensureAttached())
		{
			return false;
		}
		const uint32_t maxClients = FWasmSabHub::maxClients();
		if (this->m_wasmSlots.size() != maxClients)
		{
			this->m_wasmSlots.resize(maxClients);
		}

		bool hasActivity = false;
		const uint32_t localVersion = runtime_envelope_version();
		for (uint32_t slotIdx = 0U; slotIdx < maxClients; ++slotIdx)
		{
			const uint32_t state = FWasmSabHub::slotState(slotIdx);
			const uint32_t slotCid = FWasmSabHub::slotClientId(slotIdx);
			std::shared_ptr<FWasmSlot> &slot = this->m_wasmSlots[slotIdx];

			if (slot != nullptr &&
				(state == FWasmSabHub::kSlotStateClosing ||
				 state == FWasmSabHub::kSlotStateFree ||
				 slotCid != slot->clientId))
			{
				std::shared_ptr<FWasmSlot> dead = std::move(slot);
				if (dead->transport)
				{
					dead->transport->cancelSends();
					dead->transport->close();
				}
				if (FWasmSabHub::slotState(slotIdx) == FWasmSabHub::kSlotStateClosing)
				{
					FWasmSabHub::resetSlotToFree(slotIdx);
				}
				this->handleDisconnected(dead->clientId);
				hasActivity = true;
			}

			if (this->m_wasmSlots[slotIdx] == nullptr &&
				state == FWasmSabHub::kSlotStateConnecting &&
				slotCid != 0U)
			{
				FWasmSabHub::setSlotState(slotIdx, FWasmSabHub::kSlotStateOpen);
				std::shared_ptr<FWasmSlot> next(new FWasmSlot());
				next->service = this;
				next->clientId = slotCid;
				std::unique_ptr<FSharedMemoryServer> server(new FWasmSharedMemoryServer(slotIdx));
				next->transport.reset(new FSharedMemoryTransport(std::move(server)));
				if (next->transport->listen(slotCid, localVersion))
				{
					next->transport->setRecvCallback(&FHostConnectService::onWasmSlotRecv, next.get());
					this->m_wasmSlots[slotIdx] = std::move(next);
					this->handleConnection(slotCid);
					hasActivity = true;
				}
				else
				{
					FWasmSabHub::resetSlotToFree(slotIdx);
				}
			}
		}
		return hasActivity;
	}

	bool FHostConnectService::waitForRequest()
	{
		uint32_t pendingMask = 0U;
		const size_t count = std::min<size_t>(this->m_wasmSlots.size(), FWasmSabHub::kMaxSupportedClients);
		for (size_t i = 0U; i < count; ++i)
		{
			const auto &slot = this->m_wasmSlots[i];
			if (slot && slot->transport && slot->transport->hasPendingOutbound())
			{
				pendingMask |= (1U << static_cast<uint32_t>(i));
			}
		}
		return FWasmSabHub::waitForWake(pendingMask);
	}

	bool FHostConnectService::supportsSyncWait() const
	{
		return FWasmSabHub::supportsSyncWait();
	}
#else
	void FHostConnectService::onCreateThread(FHostConnectService *pointer)
	{
		if (pointer->m_bStopThread.load(std::memory_order_acquire))
		{
			std::lock_guard<std::mutex> lock(pointer->m_mutex);
			pointer->m_startupComplete = true;
			pointer->m_readyCv.notify_all();
			return;
		}

		FWebSocketServer *server = new FWebSocketServer();
		server->onListening([pointer](uint32_t boundPort)
							{
		if (pApplication != NULL && pApplication->eventManager() != NULL)
		{
			pApplication->eventManager()->_emit(EEventType::kConnect_Listening, static_cast<int>(boundPort));
		}
		{
			std::lock_guard<std::mutex> lock(pointer->m_mutex);
			pointer->m_startupComplete = true;
		}
		pointer->m_readyCv.notify_all(); });
		server->onClientOpen([pointer](uint32_t clientId)
							 { pointer->handleConnection(clientId); });
		server->onClientClose([pointer](uint32_t clientId)
							  { pointer->handleDisconnected(clientId); });
		server->onRecvBinaryMsg([pointer](uint32_t clientId, const uint8_t *data, uint32_t len)
								{ pointer->handleRecvBinaryMsg(clientId, data, len); });
		server->onHttpMsg([pointer](const FHttpRequest &req, FHttpResponse &resp)
						  { pointer->handleHttpMsg(req, resp); });

		{
			std::lock_guard<std::mutex> lock(pointer->m_mutex);
			if (pointer->m_bStopThread.load(std::memory_order_acquire))
			{
				delete server;
				pointer->m_startupComplete = true;
				pointer->m_readyCv.notify_all();
				return;
			}
			pointer->m_webSocketServer = server;
		}

		/** 循环探测 12500..12529 端口区间，选择首个未开启的端口同时提供 WebSocket 与 HTTP 服务 */
		for (uint32_t candidatePort = rapidlink::kHostPortStart; candidatePort <= rapidlink::kHostPortEnd; ++candidatePort)
		{
			if (pointer->m_bStopThread.load(std::memory_order_acquire))
			{
				break;
			}
			if (FWebSocketServer::isPortOpen(candidatePort))
			{
				continue;
			}
			if (server->listen(candidatePort))
			{
				break;
			}
		}

		{
			std::lock_guard<std::mutex> lock(pointer->m_mutex);
			if (!pointer->m_startupComplete)
			{
				pointer->m_startupComplete = true;
				pointer->m_readyCv.notify_all();
			}
			if (pointer->m_webSocketServer != NULL)
			{
				delete pointer->m_webSocketServer;
				pointer->m_webSocketServer = NULL;
			}
		}
	}
#endif

	void FHostConnectService::handleHttpMsg(const FHttpRequest &req, FHttpResponse &resp)
	{
		if (pApplication != NULL && pApplication->eventManager() != NULL)
		{
			pApplication->eventManager()->_emit(EEventType::kConnect_HttpMsg, &req, &resp);
		}
	}

	void FHostConnectService::handleConnection(uint32_t clientId)
	{
		FInitHostTask::send(this, clientId, runtime_envelope_version());
	}

	void FHostConnectService::handleDisconnected(uint32_t clientId)
	{
		if (clientId == 0U)
		{
			return;
		}
		bool bInitialized = false;
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			for (int i = static_cast<int>(this->m_clientIds.size()) - 1; i >= 0; --i)
			{
				if (clientId == this->m_clientIds[static_cast<size_t>(i)])
				{
					bInitialized = true;
					this->m_clientIds.erase(this->m_clientIds.begin() + i);
					break;
				}
			}
		}
#ifdef __EMSCRIPTEN__
		this->closeFastChannel(clientId);
#else
		if (bInitialized)
		{
			this->closeFastChannel(clientId);
		}
#endif
		if (bInitialized && pApplication != NULL && pApplication->taskManager() != NULL)
		{
			pApplication->taskManager()->onClientClosed(clientId);
		}
	}

	void FHostConnectService::handleRecvBinaryMsg(uint32_t clientId, const uint8_t *msg, uint32_t len)
	{
		if (clientId == 0U || msg == NULL)
		{
			return;
		}

		bool bInitialized = false;
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			for (int i = static_cast<int>(this->m_clientIds.size()) - 1; i >= 0; --i)
			{
				if (clientId == this->m_clientIds[static_cast<size_t>(i)])
				{
					bInitialized = true;
					break;
				}
			}
		}

		if (bInitialized)
		{
			if (envelope_payload_flag(msg, len) == FInitClientTask::kFlag)
			{
				return;
			}
			if (pApplication != NULL && pApplication->taskManager() != NULL)
			{
				pApplication->taskManager()->onClientMessage(clientId, msg, len);
			}
			return;
		}

		envelope_t envelope = {};
		if (envelope_decode(msg, len, &envelope) != ENVELOPE_TRUE)
		{
			return;
		}
		if (!FInitClientTask::verify(envelope))
		{
#ifdef __EMSCRIPTEN__
			this->handleDisconnected(clientId);
#else
			std::lock_guard<std::mutex> lock(this->m_mutex);
			if (this->m_webSocketServer != NULL)
			{
				this->m_webSocketServer->closeClient(clientId);
			}
#endif
			return;
		}

		if (envelope.version < runtime_envelope_version())
		{
			if (!FInitHostTask::send(this, clientId, envelope.version))
			{
				return;
			}
		}

		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			this->m_clientIds.push_back(clientId);
		}
		if (pApplication != NULL && pApplication->taskManager() != NULL)
		{
			pApplication->taskManager()->onClientOpened(clientId, envelope.version);
		}
	}

	int FHostConnectService::port()
	{
#ifdef __EMSCRIPTEN__
		return FWasmSabHub::virtualPort();
#else
		std::lock_guard<std::mutex> lock(this->m_mutex);
		return (this->m_webSocketServer != NULL && this->m_webSocketServer->isOpen())
				   ? static_cast<int>(this->m_webSocketServer->port())
				   : 0;
#endif
	}

	bool FHostConnectService::poll()
	{
#ifdef __EMSCRIPTEN__
		bool hasActivity = this->reconcileWasmSlots();
		for (size_t i = 0U; i < this->m_wasmSlots.size(); ++i)
		{
			std::shared_ptr<FWasmSlot> slot = this->m_wasmSlots[i];
			if (slot && slot->transport && slot->transport->poll())
			{
				hasActivity = true;
			}
		}
		return hasActivity;
#else
		return this->m_fastChannel != NULL && this->m_fastChannel->poll();
#endif
	}

	void FHostConnectService::beginSyncWait()
	{
#ifndef __EMSCRIPTEN__
		if (this->m_fastChannel != NULL)
		{
			this->m_fastChannel->beginSyncWait();
		}
#endif
	}

	void FHostConnectService::endSyncWait()
	{
#ifndef __EMSCRIPTEN__
		if (this->m_fastChannel != NULL)
		{
			this->m_fastChannel->endSyncWait();
		}
#endif
	}

	bool FHostConnectService::sendBinaryMsg(unsigned int client, const uint8_t *data, uint32_t len)
	{
		return this->sendBinaryParts(client, data, len, nullptr, 0U);
	}

	bool FHostConnectService::sendBinaryParts(unsigned int client, const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen)
	{
		if (head == nullptr || headLen == 0U || (bodyLen > 0U && body == nullptr))
		{
			return false;
		}
#ifdef __EMSCRIPTEN__
		for (size_t i = 0U; i < this->m_wasmSlots.size(); ++i)
		{
			std::shared_ptr<FWasmSlot> slot = this->m_wasmSlots[i];
			if (slot && slot->clientId == client && slot->transport)
			{
				return slot->transport->sendParts(head, headLen, body, bodyLen);
			}
		}
		return false;
#else
		if (this->m_fastChannel != NULL)
		{
			const auto result = this->m_fastChannel->trySendParts(client, head, headLen, body, bodyLen);
			if (result != FHostFastChannel::SendResult::Inactive)
			{
				return result == FHostFastChannel::SendResult::Sent;
			}
		}
		if (bodyLen == 0U)
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			return this->m_webSocketServer != NULL && this->m_webSocketServer->sendBinaryMsg(client, head, headLen);
		}
		const uint32_t totalLen = headLen + bodyLen;
		std::vector<uint8_t> combined(totalLen);
		std::memcpy(combined.data(), head, headLen);
		std::memcpy(combined.data() + headLen, body, bodyLen);
		std::lock_guard<std::mutex> lock(this->m_mutex);
		return this->m_webSocketServer != NULL && this->m_webSocketServer->sendBinaryMsg(client, combined.data(), totalLen);
#endif
	}

	bool FHostConnectService::createFastChannel(unsigned int clientId, uint32_t envelopeVersion, std::string &channelName)
	{
#ifdef __EMSCRIPTEN__
		(void)clientId;
		(void)envelopeVersion;
		channelName.clear();
		return false;
#else
		return this->m_fastChannel != NULL && this->m_fastChannel->prepare(clientId, envelopeVersion, channelName);
#endif
	}

	bool FHostConnectService::activateFastChannel(unsigned int clientId)
	{
#ifdef __EMSCRIPTEN__
		(void)clientId;
		return false;
#else
		return this->m_fastChannel != NULL && this->m_fastChannel->activate(clientId);
#endif
	}

	void FHostConnectService::closeFastChannel(unsigned int clientId)
	{
#ifdef __EMSCRIPTEN__
		for (size_t i = 0U; i < this->m_wasmSlots.size(); ++i)
		{
			if (this->m_wasmSlots[i] && this->m_wasmSlots[i]->clientId == clientId)
			{
				std::shared_ptr<FWasmSlot> dead = std::move(this->m_wasmSlots[i]);
				if (dead->transport)
				{
					dead->transport->cancelSends();
					dead->transport->close();
				}
				break;
			}
		}
#else
		if (this->m_fastChannel != NULL)
		{
			this->m_fastChannel->close(clientId);
		}
#endif
	}
} // namespace runtime
