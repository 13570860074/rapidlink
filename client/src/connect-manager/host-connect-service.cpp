#include "host-connect-service.h"

#include "application/application.h"
#include "event-manager/event-manager.h"
#include "system-manager/system-manager.h"
#include "task-manager/core/close-fast-channel-task.h"
#include "task-manager/core/create-fast-channel-task.h"
#include "task-manager/core/init-client-task.h"
#include "task-manager/core/init-host-task.h"

#include <utility>

namespace
{
	/** WebSocket 初始化握手超时时间 */
	constexpr auto kInitTimeout = std::chrono::milliseconds(1000);

	/** 共享内存加速通道升级握手超时时间 */
	constexpr auto kFastChannelTimeout = std::chrono::seconds(1);

	/** 握手阶段超时巡检周期（无握手会话时自动停止） */
	constexpr uint32_t kHandshakeTimerIntervalMs = 50U;

	bool decodeEnvelope(const uint8_t *data, uint32_t len, envelope_t &out)
	{
		return envelope_decode(data, len, &out) == ENVELOPE_TRUE;
	}
}

HostConnectionService::HostConnectionService()
	: m_fastChannel(std::make_unique<HostFastChannel>())
{
}

HostConnectionService::~HostConnectionService()
{
	this->destroy();
}

void HostConnectionService::onFastChannelReady(void *userData, uint32_t clientId)
{
	HostConnectionService *self = static_cast<HostConnectionService *>(userData);
	auto it = self->m_hosts.find(clientId);
	if (it != self->m_hosts.end() && !it->second.fastChannelActive)
	{
		it->second.fastChannelActive = true;
		if (EventManager *eventManager = Application::instance()->eventManager())
		{
			eventManager->_emit(EEventType::kHostBridge_FastChannelState, clientId, true);
		}
	}
	self->completeHostBind(clientId);
}

void HostConnectionService::onFastChannelFallback(void *userData, uint32_t clientId)
{
	static_cast<HostConnectionService *>(userData)->fallbackToWebSocket(clientId);
}

void HostConnectionService::onPollDispatch(void *userData)
{
	if (HostConnectionService *self = static_cast<HostConnectionService *>(userData))
	{
		self->poll(128U);
	}
}

void HostConnectionService::beginSyncWait()
{
	if (this->m_fastChannel != nullptr)
	{
		this->m_fastChannel->beginSyncWait();
	}
}

void HostConnectionService::endSyncWait()
{
	if (this->m_fastChannel != nullptr)
	{
		this->m_fastChannel->endSyncWait();
	}
}

bool HostConnectionService::isFastChannelDispatching() const
{
	return this->m_fastChannel != nullptr && this->m_fastChannel->isDispatching();
}

void HostConnectionService::init()
{
	if (this->m_initialized)
	{
		return;
	}
	this->m_initialized = true;
	this->m_accepting.store(true, std::memory_order_release);
	if (this->m_fastChannel != nullptr)
	{
		HostFastChannel::Callbacks callbacks = {};
		callbacks.userData = this;
		callbacks.onReady = &HostConnectionService::onFastChannelReady;
		callbacks.onFallback = &HostConnectionService::onFastChannelFallback;
		this->m_fastChannel->setCallbacks(callbacks);
	}
}

void HostConnectionService::destroy()
{
	this->m_accepting.store(false, std::memory_order_release);
	if (this->m_handshakeTimerActive)
	{
		this->m_handshakeTimerActive = false;
		if (Application *app = Application::instance())
		{
			if (app->systemManager() != nullptr && app->systemManager()->threadDispatchService() != nullptr)
			{
				app->systemManager()->threadDispatchService()->stopTimer();
			}
		}
	}
	if (this->m_fastChannel != nullptr)
	{
		this->m_fastChannel->setCallbacks({});
	}
	{
		std::lock_guard<std::mutex> lock(this->m_directMutex);
		this->m_directMsgClients.clear();
	}
	{
		std::lock_guard<std::mutex> lock(this->m_controlMutex);
		this->m_controlEvents.clear();
		this->m_hasControlEvents.store(false, std::memory_order_release);
	}
	while (!this->m_hosts.empty())
	{
		this->failHost(this->m_hosts.begin()->first, false);
	}
	if (this->m_fastChannel != nullptr)
	{
		this->m_fastChannel->closeAll();
	}
	this->m_initialized = false;
}

uint32_t HostConnectionService::nextClientId()
{
	this->m_nextClientId = (this->m_nextClientId + 1U) & 0xffffffffU;
	if (this->m_nextClientId == 0U)
	{
		this->m_nextClientId = 1U;
	}
	return this->m_nextClientId;
}

void HostConnectionService::bind(uint32_t port, uintptr_t token, bool probe)
{
	if (!this->m_initialized || port == 0U || port > 65535U)
	{
		if (EventManager *eventManager = Application::instance()->eventManager())
		{
			eventManager->_emit(EEventType::kHostBridge_Bind, token, 0U,
								static_cast<const HostAppInfo *>(nullptr));
		}
		return;
	}

	const uint32_t clientId = this->nextClientId();
	auto wsSlot = std::make_shared<WebSocketClient *>(nullptr);
	auto connection = std::make_unique<WebSocketClient>(
		[this, clientId, wsSlot](WebSocketClientEvent &&event)
		{
			this->handleWebSocketEvent(clientId, *wsSlot, std::move(event));
		});
	*wsSlot = connection.get();
	if (!connection->start("ws://127.0.0.1:" + std::to_string(port)))
	{
		if (EventManager *eventManager = Application::instance()->eventManager())
		{
			eventManager->_emit(EEventType::kHostBridge_Bind, token, 0U,
								static_cast<const HostAppInfo *>(nullptr));
		}
		return;
	}

	HostChannel channel;
	channel.clientId = clientId;
	channel.probe = probe;
	channel.deadline = std::chrono::steady_clock::now() + kInitTimeout;
	channel.bindToken = token;
	channel.connection = std::move(connection);
	this->m_hosts.emplace(clientId, std::move(channel));
	this->refreshSingleHostCache();
	this->updateHandshakeTimer();
}

void HostConnectionService::refreshSingleHostCache()
{
	if (this->m_hosts.size() == 1U)
	{
		auto it = this->m_hosts.begin();
		this->m_singleClientId = it->first;
		this->m_singleHost = &it->second;
	}
	else
	{
		this->m_singleClientId = 0U;
		this->m_singleHost = nullptr;
	}
}

void HostConnectionService::close(uint32_t clientId)
{
	this->failHost(clientId, true);
}

bool HostConnectionService::send(uint32_t clientId, const uint8_t *data, uint32_t len)
{
	if (!this->m_initialized || clientId == 0U || data == nullptr || len == 0U)
	{
		return false;
	}
	HostChannel *host = nullptr;
	if (this->m_singleHost != nullptr && this->m_singleClientId == clientId)
	{
		host = this->m_singleHost;
	}
	else
	{
		auto it = this->m_hosts.find(clientId);
		if (it == this->m_hosts.end())
		{
			return false;
		}
		host = &it->second;
	}
	if (!host->ready || !host->connection)
	{
		return false;
	}

	if (this->m_fastChannel != nullptr)
	{
		const auto result = this->m_fastChannel->trySend(clientId, data, len);
		if (result != HostFastChannel::SendResult::Inactive)
		{
			return result == HostFastChannel::SendResult::Sent;
		}
	}
	return host->connection->sendBinaryMsg(data, len);
}

void HostConnectionService::handleWebSocketEvent(uint32_t clientId, WebSocketClient *ws, WebSocketClientEvent &&event)
{
	if (!this->m_accepting.load(std::memory_order_acquire))
	{
		return;
	}
	switch (event.type)
	{
	case WebSocketClientEventType::Open:
		if (ws != nullptr)
		{
			const auto packet = InitClientTask::buildEnvelope(envelope_proto_version());
			if (!packet.empty())
			{
				ws->sendBinaryMsg(packet.data(), static_cast<uint32_t>(packet.size()));
			}
		}
		break;
	case WebSocketClientEventType::Error:
		break;
	case WebSocketClientEventType::Close:
		this->setDirectMsgEnabled(clientId, false);
		this->enqueueControl(ControlEvent{ControlEventType::Close, clientId, {}});
		break;
	case WebSocketClientEventType::Message:
		if (this->isDirectMsgEnabled(clientId))
		{
			if (EventManager *eventManager = Application::instance()->eventManager())
			{
				eventManager->_emit(EEventType::kHostBridge_RecvMsg, clientId, static_cast<const uint8_t *>(event.data.data()), static_cast<uint32_t>(event.data.size()));
			}
			return;
		}
		this->enqueueControl(ControlEvent{ControlEventType::HandshakeMessage, clientId, std::move(event.data)});
		break;
	}
}

void HostConnectionService::enqueueControl(ControlEvent &&event)
{
	{
		std::lock_guard<std::mutex> lock(this->m_controlMutex);
		if (!this->m_accepting.load(std::memory_order_acquire))
		{
			return;
		}
		this->m_controlEvents.push_back(std::move(event));
		this->m_hasControlEvents.store(true, std::memory_order_release);
	}
	if (Application *app = Application::instance())
	{
		if (app->systemManager() != nullptr && app->systemManager()->threadDispatchService() != nullptr)
		{
			app->systemManager()->threadDispatchService()->post(&HostConnectionService::onPollDispatch, this);
		}
	}
}

void HostConnectionService::setDirectMsgEnabled(uint32_t clientId, bool enabled)
{
	std::lock_guard<std::mutex> lock(this->m_directMutex);
	if (enabled)
	{
		this->m_directMsgClients.insert(clientId);
	}
	else
	{
		this->m_directMsgClients.erase(clientId);
	}
}

bool HostConnectionService::isDirectMsgEnabled(uint32_t clientId)
{
	std::lock_guard<std::mutex> lock(this->m_directMutex);
	return this->m_directMsgClients.find(clientId) != this->m_directMsgClients.end();
}

void HostConnectionService::updateHandshakeTimer()
{
	bool needTimer = false;
	for (const auto &entry : this->m_hosts)
	{
		if (!entry.second.ready || (this->m_fastChannel != nullptr && this->m_fastChannel->isOpening(entry.first)))
		{
			needTimer = true;
			break;
		}
	}
	if (needTimer == this->m_handshakeTimerActive)
	{
		return;
	}
	Application *app = Application::instance();
	if (app == nullptr || app->systemManager() == nullptr || app->systemManager()->threadDispatchService() == nullptr)
	{
		return;
	}
	this->m_handshakeTimerActive = needTimer;
	if (needTimer)
	{
		app->systemManager()->threadDispatchService()->startTimer(
			&HostConnectionService::onPollDispatch, this, kHandshakeTimerIntervalMs);
	}
	else
	{
		app->systemManager()->threadDispatchService()->stopTimer();
	}
}

size_t HostConnectionService::poll(
	size_t maxEvents, HostFastChannel::DirectMessageFn tryDirect, void *userData)
{
	if (!this->m_initialized || this->m_inPoll || maxEvents == 0U)
	{
		return 0U;
	}
	this->m_inPoll = true;

	size_t handled = 0U;
	bool stateChanged = false;
	if (this->m_hasControlEvents.load(std::memory_order_acquire))
	{
		std::deque<ControlEvent> batch;
		{
			std::lock_guard<std::mutex> lock(this->m_controlMutex);
			batch.swap(this->m_controlEvents);
			this->m_hasControlEvents.store(false, std::memory_order_release);
		}
		for (const ControlEvent &event : batch)
		{
			this->handleControlEvent(event);
			++handled;
		}
		stateChanged = true;
	}
	if (this->m_handshakeTimerActive)
	{
		this->checkInitTimeouts();
		stateChanged = true;
	}
	if (this->m_fastChannel != nullptr && handled < maxEvents)
	{
		handled += this->m_fastChannel->poll(maxEvents - handled, tryDirect, userData);
	}
	if (stateChanged)
	{
		this->updateHandshakeTimer();
	}

	this->m_inPoll = false;
	return handled;
}

void HostConnectionService::handleControlEvent(const ControlEvent &event)
{
	auto it = this->m_hosts.find(event.clientId);
	if (it == this->m_hosts.end() || !it->second.connection)
	{
		return;
	}
	if (event.type == ControlEventType::Close)
	{
		this->failHost(event.clientId, true);
		return;
	}

	const uint8_t *data = event.data.data();
	const uint32_t len = static_cast<uint32_t>(event.data.size());
	envelope_t envelope = {};

	/** 阶段 1：处理宿主初始化握手（InitHostTask），协商 Envelope 版本 */
	if (!it->second.ready)
	{
		if (decodeEnvelope(data, len, envelope) &&
			envelope.flag == InitHostTask::kFlag)
		{
			if (envelope.version < envelope_proto_version())
			{
				const auto packet = InitClientTask::buildEnvelope(envelope.version);
				it->second.connection->sendBinaryMsg(packet.data(), static_cast<uint32_t>(packet.size()));
			}
			HostAppInfo info;
			if (!InitHostTask::decodeEnvelope(envelope, info))
			{
				this->failHost(event.clientId, false);
				return;
			}
			if (info.hostPort == 0)
			{
				info.hostPort = static_cast<int32_t>(it->second.appInfo.hostPort);
			}
			it->second.ready = true;
			it->second.envelopeVersion = envelope.version;
			it->second.appInfo = std::move(info);
			if (it->second.probe)
			{
				this->completeHostBind(event.clientId);
			}
			else
			{
				this->requestFastChannel(event.clientId);
			}
		}
		return;
	}

	/** 阶段 2：识别共享内存加速通道创建回复 */
	if (decodeEnvelope(data, len, envelope) &&
		envelope.type == ENVELOPE_MESSAGE_RESPONSE &&
		this->m_fastChannel != nullptr &&
		this->m_fastChannel->isOpening(event.clientId) &&
		envelope.id == it->second.fastChannelAttempt)
	{
		this->handleFastChannelReply(event.clientId, envelope);
		return;
	}

	if (EventManager *eventManager = Application::instance()->eventManager())
	{
		eventManager->_emit(EEventType::kHostBridge_RecvMsg, event.clientId, data, len);
	}
}

void HostConnectionService::checkInitTimeouts()
{
	const auto now = std::chrono::steady_clock::now();
	EventManager *eventManager = Application::instance()->eventManager();
	for (auto it = this->m_hosts.begin(); it != this->m_hosts.end();)
	{
		if (!it->second.ready && now >= it->second.deadline)
		{
			const uint32_t clientId = it->first;
			const uintptr_t token = it->second.bindToken;
			this->setDirectMsgEnabled(clientId, false);
			it = this->m_hosts.erase(it);
			this->refreshSingleHostCache();
			if (eventManager != nullptr)
			{
				eventManager->_emit(EEventType::kHostBridge_Bind, token, 0U,
									static_cast<const HostAppInfo *>(nullptr));
			}
		}
		else
		{
			++it;
		}
	}
}

void HostConnectionService::requestFastChannel(uint32_t clientId)
{
	auto it = this->m_hosts.find(clientId);
	if (it == this->m_hosts.end() || !it->second.connection || this->m_fastChannel == nullptr)
	{
		return;
	}
	auto &channel = it->second;
	channel.fastChannelAttempt = (channel.fastChannelAttempt == 0U || channel.fastChannelAttempt >= UINT32_MAX - 1U)
									 ? 1U
									 : (channel.fastChannelAttempt + 2U);

	this->m_fastChannel->beginOpening(clientId, std::chrono::steady_clock::now() + kFastChannelTimeout);
	const auto packet = CreateFastChannelTask::buildEnvelope(channel.envelopeVersion, channel.fastChannelAttempt);
	if (packet.empty() || !channel.connection->sendBinaryMsg(packet.data(), static_cast<uint32_t>(packet.size())))
	{
		this->m_fastChannel->close(clientId);
		this->completeHostBind(clientId);
	}
}

void HostConnectionService::handleFastChannelReply(uint32_t clientId, const envelope_t &envelope)
{
	auto it = this->m_hosts.find(clientId);
	const uint32_t envelopeVersion = it != this->m_hosts.end() ? it->second.envelopeVersion : envelope.version;
	std::string channelName;
	if (!CreateFastChannelTask::decodeReply(envelope, channelName) ||
		this->m_fastChannel == nullptr ||
		!this->m_fastChannel->open(clientId, channelName, envelopeVersion))
	{
		this->fallbackToWebSocket(clientId);
	}
}

void HostConnectionService::fallbackToWebSocket(uint32_t clientId)
{
	if (this->m_fastChannel != nullptr)
	{
		this->m_fastChannel->close(clientId);
	}
	auto it = this->m_hosts.find(clientId);
	if (it == this->m_hosts.end() || !it->second.connection)
	{
		return;
	}
	if (it->second.fastChannelActive)
	{
		it->second.fastChannelActive = false;
		if (EventManager *eventManager = Application::instance()->eventManager())
		{
			eventManager->_emit(EEventType::kHostBridge_FastChannelState, clientId, false);
		}
	}
	const auto packet = CloseFastChannelTask::buildEnvelope(it->second.envelopeVersion, it->second.fastChannelAttempt);
	if (!packet.empty())
	{
		(void)it->second.connection->sendBinaryMsg(packet.data(), static_cast<uint32_t>(packet.size()));
	}
	this->completeHostBind(clientId);
}

void HostConnectionService::completeHostBind(uint32_t clientId)
{
	auto it = this->m_hosts.find(clientId);
	if (it == this->m_hosts.end() || !it->second.ready || it->second.bindCompleted)
	{
		return;
	}
	it->second.bindCompleted = true;
	this->setDirectMsgEnabled(clientId, true);
	const uintptr_t bindToken = it->second.bindToken;
	const HostAppInfo appInfo = it->second.appInfo;
	this->updateHandshakeTimer();
	if (EventManager *eventManager = Application::instance()->eventManager())
	{
		eventManager->_emit(EEventType::kHostBridge_Open, clientId, appInfo.envelopeProtoVersion);
		eventManager->_emit(EEventType::kHostBridge_Bind, bindToken, clientId,
							static_cast<const HostAppInfo *>(&appInfo));
	}
}

void HostConnectionService::failHost(uint32_t clientId, bool notifyClose)
{
	this->setDirectMsgEnabled(clientId, false);
	auto it = this->m_hosts.find(clientId);
	if (it == this->m_hosts.end())
	{
		return;
	}
	const bool wasReady = it->second.ready;
	const bool bindCompleted = it->second.bindCompleted;
	const bool wasFastChannelActive = it->second.fastChannelActive;
	const uintptr_t bindToken = it->second.bindToken;
	if (this->m_fastChannel != nullptr)
	{
		this->m_fastChannel->close(clientId);
	}
	this->m_hosts.erase(it);
	this->refreshSingleHostCache();
	this->updateHandshakeTimer();

	EventManager *eventManager = Application::instance()->eventManager();
	if (eventManager == nullptr)
	{
		return;
	}
	if (wasFastChannelActive)
	{
		eventManager->_emit(EEventType::kHostBridge_FastChannelState, clientId, false);
	}
	if (!bindCompleted)
	{
		eventManager->_emit(EEventType::kHostBridge_Bind, bindToken, 0U,
							static_cast<const HostAppInfo *>(nullptr));
	}
	if (notifyClose && wasReady)
	{
		eventManager->_emit(EEventType::kHostBridge_Close, clientId);
	}
}
