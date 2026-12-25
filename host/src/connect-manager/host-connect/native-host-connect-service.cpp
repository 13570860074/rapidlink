#include "native-host-connect-service.h"
#include "FHostRegistry.h"
#include "application/application.h"
#include "connect-manager/host-fast-channel/host-fast-channel.h"
#include "connect-manager/websocket/websocket-server.h"
#include "event-manager/event-manager.h"
#include <chrono>
#include <cstring>
#include <vector>

namespace runtime
{

	FNativeHostConnectService::FNativeHostConnectService()
		: m_bStopThread(false),
		  m_startupComplete(false),
		  m_webSocketServer(NULL),
		  m_fastChannel(NULL)
	{
	}

	FNativeHostConnectService::~FNativeHostConnectService()
	{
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
		delete this->m_fastChannel;
		this->m_fastChannel = NULL;
	}

	void FNativeHostConnectService::onInit()
	{
		this->m_fastChannel = new FHostFastChannel();
		this->m_fastChannel->onInit();
		this->m_bStopThread.store(false, std::memory_order_release);
		{
			std::lock_guard<std::mutex> lock(this->m_mutex);
			this->m_startupComplete = false;
		}
		this->m_thread = std::thread(FNativeHostConnectService::onCreateThread, this);

		std::unique_lock<std::mutex> lock(this->m_mutex);
		this->m_readyCv.wait_for(lock, std::chrono::milliseconds(2000), [this]()
								 { return this->m_startupComplete || this->m_bStopThread.load(std::memory_order_acquire); });
	}

	void FNativeHostConnectService::onCreateThread(FNativeHostConnectService *pointer)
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
		pApplication->eventManager()->_emit(EEventType::kConnect_Listening, static_cast<int>(boundPort));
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

	void FNativeHostConnectService::closeClient(uint32_t clientId)
	{
		std::lock_guard<std::mutex> lock(this->m_mutex);
		if (this->m_webSocketServer != NULL)
		{
			this->m_webSocketServer->closeClient(clientId);
		}
	}

	int FNativeHostConnectService::port()
	{
		std::lock_guard<std::mutex> lock(this->m_mutex);
		return (this->m_webSocketServer != NULL && this->m_webSocketServer->isOpen()) ? static_cast<int>(this->m_webSocketServer->port()) : 0;
	}

	bool FNativeHostConnectService::poll()
	{
		return this->m_fastChannel->poll();
	}

	void FNativeHostConnectService::beginSyncWait()
	{
		this->m_fastChannel->beginSyncWait();
	}

	void FNativeHostConnectService::endSyncWait()
	{
		this->m_fastChannel->endSyncWait();
	}

	bool FNativeHostConnectService::sendBinaryParts(unsigned int client, const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen)
	{
		if (head == nullptr || headLen == 0U || (bodyLen > 0U && body == nullptr))
		{
			return false;
		}
		const auto result = this->m_fastChannel->trySendParts(client, head, headLen, body, bodyLen);
		if (result != FHostFastChannel::SendResult::Inactive)
		{
			return result == FHostFastChannel::SendResult::Sent;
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
	}

	bool FNativeHostConnectService::createFastChannel(unsigned int clientId, uint32_t envelopeVersion, std::string &channelName)
	{
		return this->m_fastChannel->prepare(clientId, envelopeVersion, channelName);
	}

	bool FNativeHostConnectService::activateFastChannel(unsigned int clientId)
	{
		return this->m_fastChannel->activate(clientId);
	}

	void FNativeHostConnectService::closeFastChannel(unsigned int clientId)
	{
		this->m_fastChannel->close(clientId);
	}

	bool FNativeHostConnectService::supportsSyncWait() const
	{
		return true;
	}
} // namespace runtime
