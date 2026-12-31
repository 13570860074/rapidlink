#include "host-connect-service.h"
#include "protocol/wire-limits.h"

#include "application/application.h" // libuv 在 Windows 上需先引入 Winsock2
#include "FSystem.h"
#include "connect-manager/host-fast-channel/host-fast-channel.h"
#include "connect-manager/http-websocket/websocket-client.h"
#include "event-manager/event-manager.h"
#include "system-manager/system-manager.h"
#include "protocol/core/close-fast-channel-task.h"
#include "protocol/core/create-fast-channel-task.h"
#include "protocol/core/init-client-task.h"
#include "protocol/core/init-host-task.h"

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

    bool sendInitClient(WebSocketClient &socket, uint32_t version, const std::vector<uint8_t> &payload)
    {
        const auto packet = InitClientTask::buildEnvelopeFromPayload(version, payload);
        return !packet.empty() && socket.sendBinary(packet.data(), static_cast<uint32_t>(packet.size()));
    }

    void notifyBindFailure(uintptr_t token)
    {
        if (EventManager *eventManager = Application::instance()->eventManager())
        {
            eventManager->_emit(EEventType::kHostBridge_Bind, token, 0U, static_cast<const HostAppInfo *>(nullptr));
        }
    }
} // namespace

HostConnectionService::HostConnectionService(const ConnectionDispatch &dispatch)
    : m_fastChannel(std::make_shared<HostFastChannel>(dispatch))
{
}

HostConnectionService::~HostConnectionService()
{
    this->destroy();
}

void HostConnectionService::onFastChannelReady(void *userData, uint32_t clientId)
{
    HostConnectionService *self = static_cast<HostConnectionService *>(userData);
    auto it = self->m_sessions.find(clientId);
    if (it != self->m_sessions.end() && !it->second.fastChannelAnnounced)
    {
        it->second.fastChannelAnnounced = true;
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
    this->m_fastChannel->beginSyncWait();
}

void HostConnectionService::endSyncWait()
{
    this->m_fastChannel->endSyncWait();
}

bool HostConnectionService::isFastChannelDispatching() const
{
    return this->m_fastChannel->isDispatching();
}

void HostConnectionService::init()
{
    if (this->m_initialized)
    {
        return;
    }
    this->m_initialized = true;
    this->m_connectionEvents.start();
    HostFastChannel::Callbacks callbacks = {};
    callbacks.userData = this;
    callbacks.onReady = &HostConnectionService::onFastChannelReady;
    callbacks.onFallback = &HostConnectionService::onFastChannelFallback;
    this->m_fastChannel->setCallbacks(callbacks);
}

void HostConnectionService::destroy()
{
    if (!this->m_initialized)
    {
        return;
    }
    this->m_initialized = false;
    this->m_connectionEvents.stop();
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
    this->m_fastChannel->setCallbacks({});
    {
        std::lock_guard<std::mutex> lock(this->m_directMutex);
        this->m_directDispatchClients.clear();
        this->m_fastChannelAttemptIds.clear();
    }
    while (!this->m_sessions.empty())
    {
        this->closeHostSession(this->m_sessions.begin()->first, false);
    }
    this->m_fastChannel->closeAll();
}

uint32_t HostConnectionService::nextClientId()
{
    ++this->m_nextClientId;
    if (this->m_nextClientId == 0U)
    {
        this->m_nextClientId = 1U;
    }
    return this->m_nextClientId;
}

void HostConnectionService::bind(uint32_t port, uintptr_t token, bool probe, const std::vector<uint8_t> &metadata)
{
    if (!this->m_initialized || port == 0U || port > 65535U || metadata.size() > rapidlink::kMaxMetadataSize)
    {
        notifyBindFailure(token);
        return;
    }

    const uint32_t clientId = this->nextClientId();
    auto initPayload = std::make_shared<const std::vector<uint8_t>>(
        InitClientTask::encodePayload(FSystem::GetCurrentProcessId(), metadata));
    auto connection = std::make_unique<WebSocketClient>(
        [this, clientId, initPayload](WebSocketClient &source, WebSocketClientEvent &&event) {
            this->handleWebSocketEvent(clientId, source, *initPayload, std::move(event));
        });
    if (!connection->start("ws://127.0.0.1:" + std::to_string(port)))
    {
        notifyBindFailure(token);
        return;
    }

    HostSession channel;
    channel.probe = probe;
    channel.handshakeDeadline = std::chrono::steady_clock::now() + kInitTimeout;
    channel.bindToken = token;
    channel.initPayload = std::move(initPayload);
    channel.connection = std::move(connection);
    this->m_sessions.emplace(clientId, std::move(channel));
    this->refreshSingleSessionCache();
    this->updateHandshakeTimer();
}

/** 仅剩一条连接时缓存对应会话，增删连接后必须重新判断缓存是否有效。 */
void HostConnectionService::refreshSingleSessionCache()
{
    if (this->m_sessions.size() == 1U)
    {
        auto it = this->m_sessions.begin();
        this->m_singleClientId = it->first;
        this->m_singleSession = &it->second;
    }
    else
    {
        this->m_singleClientId = 0U;
        this->m_singleSession = nullptr;
    }
}

void HostConnectionService::close(uint32_t clientId)
{
    this->closeHostSession(clientId, true);
}

/** 只有快通道未启用时才走 WebSocket。已尝试发送后若失败，不能跨通道重放同一业务帧。 */
bool HostConnectionService::send(uint32_t clientId, const uint8_t *data, uint32_t len, const uint8_t *payload,
                                 uint32_t size)
{
    if (!this->m_initialized || clientId == 0U || data == nullptr || len == 0U || len > rapidlink::kMaxWireFrameBytes ||
        size > rapidlink::kMaxWireFrameBytes - len || (size && !payload))
    {
        return false;
    }
    HostSession *host = nullptr;
    if (this->m_singleSession != nullptr && this->m_singleClientId == clientId)
    {
        host = this->m_singleSession;
    }
    else
    {
        auto it = this->m_sessions.find(clientId);
        if (it == this->m_sessions.end())
        {
            return false;
        }
        host = &it->second;
    }
    if (host->state == BindState::Handshaking || !host->connection)
    {
        return false;
    }

    const auto result = this->m_fastChannel->trySend(clientId, data, len, payload, size);
    if (result != HostFastChannel::SendResult::Inactive)
    {
        if (result == HostFastChannel::SendResult::Failed && host->fastChannelAnnounced)
        {
            this->closeHostSession(clientId, true);
        }
        return result == HostFastChannel::SendResult::Sent;
    }
    if (!size)
        return host->connection->sendBinary(data, len);
    std::vector<uint8_t> packet;
    packet.reserve(len + size);
    packet.insert(packet.end(), data, data + len);
    packet.insert(packet.end(), payload, payload + size);
    return host->connection->sendBinary(packet.data(), len + size);
}

void HostConnectionService::handleWebSocketEvent(uint32_t clientId, WebSocketClient &socket,
                                                 const std::vector<uint8_t> &initPayload, WebSocketClientEvent &&event)
{
    if (!this->m_connectionEvents.accepting())
    {
        return;
    }
    switch (event.type)
    {
    case WebSocketClientEventType::Open: {
        sendInitClient(socket, envelope_proto_version(), initPayload);
        break;
    }
    case WebSocketClientEventType::Error:
        break;
    case WebSocketClientEventType::Close:
        this->m_fastChannel->abortSends(clientId);
        this->setDirectDispatchEnabled(clientId, false);
        this->enqueueEvent(ConnectionEvent{ConnectionEventType::Close, clientId, {}});
        break;
    case WebSocketClientEventType::Message:
        if (!this->isFastChannelControlReply(clientId, event.data.data(), static_cast<uint32_t>(event.data.size())) &&
            this->m_connectionEvents.canDispatchDirectly() && this->isDirectDispatchEnabled(clientId))
        {
            if (EventManager *eventManager = Application::instance()->eventManager())
            {
                eventManager->_emit(EEventType::kHostBridge_RecvMsg, clientId,
                                    static_cast<const uint8_t *>(event.data.data()),
                                    static_cast<uint32_t>(event.data.size()));
            }
            return;
        }
        this->enqueueEvent(ConnectionEvent{ConnectionEventType::BinaryMessage, clientId, std::move(event.data)});
        break;
    }
}

void HostConnectionService::enqueueEvent(ConnectionEvent &&event)
{
    if (!this->m_connectionEvents.push(std::move(event)))
    {
        return;
    }
    if (Application *app = Application::instance())
    {
        if (app->systemManager() != nullptr && app->systemManager()->threadDispatchService() != nullptr)
        {
            app->systemManager()->threadDispatchService()->post(&HostConnectionService::onPollDispatch, this);
        }
    }
}

void HostConnectionService::setDirectDispatchEnabled(uint32_t clientId, bool enabled)
{
    std::lock_guard<std::mutex> lock(this->m_directMutex);
    if (enabled)
    {
        this->m_directDispatchClients.insert(clientId);
    }
    else
    {
        this->m_directDispatchClients.erase(clientId);
    }
}

bool HostConnectionService::isDirectDispatchEnabled(uint32_t clientId)
{
    std::lock_guard<std::mutex> lock(this->m_directMutex);
    return this->m_directDispatchClients.find(clientId) != this->m_directDispatchClients.end();
}

/** 区分升级握手的控制回复与普通业务回复，防止迟到的升级结果占用业务回调。 */
bool HostConnectionService::isFastChannelControlReply(uint32_t clientId, const uint8_t *data, uint32_t len)
{
    if (data == nullptr || len < envelope_header_size(0U) ||
        envelope_payload_type(data, len) != ENVELOPE_MESSAGE_RESPONSE)
    {
        return false;
    }
    if (envelope_payload_flag(data, len) == CreateFastChannelTask::kFlag)
    {
        return true;
    }
    envelope_t envelope = {};
    if (!decodeEnvelope(data, len, envelope))
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(this->m_directMutex);
    auto it = this->m_fastChannelAttemptIds.find(clientId);
    return it != this->m_fastChannelAttemptIds.end() && it->second != 0ULL && envelope.id == it->second;
}

void HostConnectionService::updateHandshakeTimer()
{
    bool needTimer = false;
    for (const auto &entry : this->m_sessions)
    {
        if (entry.second.state != BindState::Bound)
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
        app->systemManager()->threadDispatchService()->startTimer(&HostConnectionService::onPollDispatch, this,
                                                                  kHandshakeTimerIntervalMs);
    }
    else
    {
        app->systemManager()->threadDispatchService()->stopTimer();
    }
}

size_t HostConnectionService::poll(size_t maxEvents, DirectMessageFn tryDirect, void *userData)
{
    if (!this->m_initialized || this->m_inPoll || maxEvents == 0U)
    {
        return 0U;
    }
    this->m_inPoll = true;

    size_t handled = this->m_connectionEvents.drainBatch(
        [this](ConnectionEvent &&event) { this->handleConnectionEvent(std::move(event)); });
    bool stateChanged = handled != 0U;
    if (this->m_handshakeTimerActive)
    {
        this->checkInitTimeouts();
        stateChanged = true;
    }
    if (handled < maxEvents)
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

void HostConnectionService::handleConnectionEvent(ConnectionEvent &&event)
{
    auto it = this->m_sessions.find(event.clientId);
    if (it == this->m_sessions.end() || !it->second.connection)
    {
        return;
    }
    if (event.type == ConnectionEventType::Close)
    {
        this->closeHostSession(event.clientId, true);
        return;
    }

    auto &channel = it->second;
    const uint8_t *data = event.data.data();
    const uint32_t len = static_cast<uint32_t>(event.data.size());
    envelope_t envelope = {};

    /** 阶段 1：处理宿主初始化握手（InitHostTask），校验 Envelope 版本 */
    if (channel.state == BindState::Handshaking)
    {
        const uint32_t localVersion = envelope_proto_version();
        if (envelope_payload_version(data, len) > localVersion || !decodeEnvelope(data, len, envelope) ||
            envelope.flag != InitHostTask::kFlag)
        {
            return;
        }
        /** 对端首包版本较低时先补发，再用同一版本请求升级快通道。 */
        if (!InitHostTask::decodeEnvelope(envelope, channel.appInfo) ||
            (envelope.version < localVersion &&
             !sendInitClient(*channel.connection, envelope.version, *channel.initPayload)))
        {
            this->closeHostSession(event.clientId, false);
            return;
        }
        channel.state = BindState::Negotiating;
        if (channel.probe)
        {
            this->completeHostBind(event.clientId);
        }
        else
        {
            this->requestFastChannel(event.clientId, channel);
        }
        return;
    }

    /** 阶段 2：识别共享内存加速通道创建回复（含回退后的迟到控制回复） */
    if (decodeEnvelope(data, len, envelope) && envelope.type == ENVELOPE_MESSAGE_RESPONSE)
    {
        const bool matchesAttempt = channel.fastChannelAttemptId != 0ULL && envelope.id == channel.fastChannelAttemptId;
        if (matchesAttempt && this->m_fastChannel->isOpening(event.clientId))
        {
            this->handleFastChannelReply(event.clientId, channel.appInfo.envelopeProtoVersion, envelope);
            return;
        }
        if (matchesAttempt || envelope.flag == CreateFastChannelTask::kFlag)
        {
            if (channel.state == BindState::Bound && !channel.fastChannelAnnounced)
            {
                sendCloseFastChannel(channel, envelope.id);
            }
            return;
        }
    }

    /** 绑定尚未完成（仍在升级快通道）时先暂存早期业务消息，防止宿主 onOpen 首包丢失 */
    if (channel.state != BindState::Bound)
    {
        channel.earlyMessages.push_back(std::move(event.data));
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
    /** 绑定失败通知可能触发其他连接关闭，遍历结束后再清理。 */
    std::vector<uint32_t> expired;
    for (const auto &entry : this->m_sessions)
    {
        if (entry.second.state == BindState::Handshaking && now >= entry.second.handshakeDeadline)
        {
            expired.push_back(entry.first);
        }
    }
    for (const uint32_t clientId : expired)
    {
        this->closeHostSession(clientId, false);
    }
}

void HostConnectionService::requestFastChannel(uint32_t clientId, HostSession &channel)
{
    if (channel.fastChannelAttemptId < rapidlink::kFirstClientControlId ||
        channel.fastChannelAttemptId >= rapidlink::kMaxWireId - 1ULL)
    {
        channel.fastChannelAttemptId = rapidlink::kFirstClientControlId;
    }
    else
    {
        channel.fastChannelAttemptId += 2ULL;
    }
    {
        std::lock_guard<std::mutex> lock(this->m_directMutex);
        this->m_fastChannelAttemptIds[clientId] = channel.fastChannelAttemptId;
    }

    this->m_fastChannel->beginOpening(clientId, std::chrono::steady_clock::now() + kFastChannelTimeout);
    const auto packet =
        CreateFastChannelTask::buildEnvelope(channel.appInfo.envelopeProtoVersion, channel.fastChannelAttemptId);
    if (packet.empty() || !channel.connection->sendBinary(packet.data(), static_cast<uint32_t>(packet.size())))
    {
        this->m_fastChannel->close(clientId);
        this->completeHostBind(clientId);
    }
}

void HostConnectionService::handleFastChannelReply(uint32_t clientId, uint32_t envelopeVersion,
                                                   const envelope_t &envelope)
{
    std::string channelName;
    if (!CreateFastChannelTask::decodeReply(envelope, channelName) ||
        !this->m_fastChannel->open(clientId, channelName, envelopeVersion))
    {
        this->fallbackToWebSocket(clientId);
    }
}

void HostConnectionService::sendCloseFastChannel(const HostSession &channel, uint64_t attemptId)
{
    const auto packet = CloseFastChannelTask::buildEnvelope(channel.appInfo.envelopeProtoVersion, attemptId);
    if (!packet.empty())
    {
        (void)channel.connection->sendBinary(packet.data(), static_cast<uint32_t>(packet.size()));
    }
}

/** 仅在握手阶段允许回退。已启用的通道故障时通过断连结算在途调用。 */
void HostConnectionService::fallbackToWebSocket(uint32_t clientId)
{
    this->m_fastChannel->close(clientId);
    auto it = this->m_sessions.find(clientId);
    if (it == this->m_sessions.end() || !it->second.connection)
    {
        return;
    }
    if (it->second.fastChannelAnnounced)
    {
        // 已启用的通道可能还有半帧或在途调用。关闭整个会话，不能切回 WS 继续发送。
        this->closeHostSession(clientId, true);
        return;
    }
    sendCloseFastChannel(it->second, it->second.fastChannelAttemptId);
    this->completeHostBind(clientId);
}

/** 先公布版本和同步能力，再投递绑定结果及握手期间暂存的消息。回调后复查会话是否仍存在。 */
void HostConnectionService::completeHostBind(uint32_t clientId)
{
    auto it = this->m_sessions.find(clientId);
    if (it == this->m_sessions.end() || it->second.state != BindState::Negotiating)
    {
        return;
    }
    it->second.state = BindState::Bound;
    const uintptr_t bindToken = it->second.bindToken;
    const HostAppInfo appInfo = it->second.appInfo;
    std::deque<std::vector<uint8_t>> earlyMessages;
    earlyMessages.swap(it->second.earlyMessages);
    this->updateHandshakeTimer();
    if (EventManager *eventManager = Application::instance()->eventManager())
    {
        eventManager->_emit(EEventType::kHostBridge_Open, clientId, appInfo.envelopeProtoVersion, appInfo.syncFlag);
        eventManager->_emit(EEventType::kHostBridge_Bind, bindToken, clientId,
                            static_cast<const HostAppInfo *>(&appInfo));
        for (const auto &msg : earlyMessages)
        {
            if (!msg.empty())
            {
                eventManager->_emit(EEventType::kHostBridge_RecvMsg, clientId, msg.data(),
                                    static_cast<uint32_t>(msg.size()));
            }
        }
    }
    if (this->m_sessions.find(clientId) != this->m_sessions.end())
    {
        this->setDirectDispatchEnabled(clientId, true);
    }
}

void HostConnectionService::closeHostSession(uint32_t clientId, bool notifyClose)
{
    {
        std::lock_guard<std::mutex> lock(this->m_directMutex);
        this->m_directDispatchClients.erase(clientId);
        this->m_fastChannelAttemptIds.erase(clientId);
    }
    auto it = this->m_sessions.find(clientId);
    if (it == this->m_sessions.end())
    {
        return;
    }
    const bool handshakeCompleted = it->second.state != BindState::Handshaking;
    const bool bindCompleted = it->second.state == BindState::Bound;
    const bool wasFastChannelAnnounced = it->second.fastChannelAnnounced;
    const uintptr_t bindToken = it->second.bindToken;
    this->m_fastChannel->close(clientId);
    this->m_sessions.erase(it);
    this->refreshSingleSessionCache();
    if (this->m_initialized && !this->m_inPoll)
    {
        this->updateHandshakeTimer();
    }

    EventManager *eventManager = Application::instance()->eventManager();
    if (eventManager == nullptr)
    {
        return;
    }
    if (wasFastChannelAnnounced)
    {
        eventManager->_emit(EEventType::kHostBridge_FastChannelState, clientId, false);
    }
    if (!bindCompleted)
    {
        notifyBindFailure(bindToken);
    }
    if (notifyClose && handshakeCompleted)
    {
        eventManager->_emit(EEventType::kHostBridge_Close, clientId);
    }
}
