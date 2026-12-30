#ifndef RAPIDLINK_CLIENT_HOST_CONNECTION_SERVICE_H
#define RAPIDLINK_CLIENT_HOST_CONNECTION_SERVICE_H

#include "connect-manager/connection-types.h"
#include "envelope.h"
#include "protocol/host-app-info.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class HostFastChannel;
class WebSocketClient;
struct WebSocketClientEvent;

/**
 * 客户端侧宿主连接服务（与 host 侧 FHostConnectionService 对称）：
 * 1. 维护 WebSocket 控制面连接与 core 标准 UTF-8 JSON 控制握手协商；
 * 2. 协调 HostFastChannel 完成每连接独占 共享内存加速通道升级与回退；
 * 3. 已就绪连接的业务消息由工作线程直推 EventManager -> TaskManager（单级队列）。
 */
class HostConnectionService
{
public:
	explicit HostConnectionService(const ConnectionDispatch &dispatch);
	~HostConnectionService();

	HostConnectionService(const HostConnectionService &) = delete;
	HostConnectionService &operator=(const HostConnectionService &) = delete;

	void init();
	void destroy();

	/** 优先排空已排队的连接事件以保持顺序，剩余预算用于快速通道轮询。 */
	size_t poll(size_t maxEvents = 128U, DirectMessageFn tryDirect = nullptr, void *userData = nullptr);

	void beginSyncWait();
	void endSyncWait();
	bool isFastChannelDispatching() const;

	void bind(
		uint32_t port,
		uintptr_t token,
		bool probe = false,
		const std::vector<uint8_t> &metadata = std::vector<uint8_t>());
	void close(uint32_t clientId);
	bool send(uint32_t clientId, const uint8_t *data, uint32_t len);

private:
	enum class ConnectionEventType
	{
		BinaryMessage,
		Close,
	};

	struct ConnectionEvent
	{
		ConnectionEventType type = ConnectionEventType::Close;
		uint32_t clientId = 0U;
		std::vector<uint8_t> data;
	};

	enum class BindState
	{
		Handshaking,
		Negotiating,
		Bound,
	};

	struct HostSession
	{
		BindState state = BindState::Handshaking;
		bool probe = false;
		std::chrono::steady_clock::time_point handshakeDeadline;
		uintptr_t bindToken = 0U;
		/** 记录对外通知状态，通道本身由 HostFastChannel 管理。 */
		bool fastChannelAnnounced = false;
		HostAppInfo appInfo;
		uint64_t fastChannelAttemptId = 0ULL;
		std::deque<std::vector<uint8_t>> earlyMessages;
		/** 首发和降版本补发共用同一份握手身份。 */
		std::shared_ptr<const std::vector<uint8_t>> initPayload;
		std::unique_ptr<WebSocketClient> connection;
	};

	static void onFastChannelReady(void *userData, uint32_t clientId);
	static void onFastChannelFallback(void *userData, uint32_t clientId);
	static void onPollDispatch(void *userData);

	void handleWebSocketEvent(uint32_t clientId, WebSocketClient &socket, const std::vector<uint8_t> &initPayload, WebSocketClientEvent &&event);
	void enqueueEvent(ConnectionEvent &&event);
	void handleConnectionEvent(ConnectionEvent &&event);

	void setDirectDispatchEnabled(uint32_t clientId, bool enabled);
	bool isDirectDispatchEnabled(uint32_t clientId);
	bool isFastChannelControlReply(uint32_t clientId, const uint8_t *data, uint32_t len);
	void updateHandshakeTimer();

	void checkInitTimeouts();
	void requestFastChannel(uint32_t clientId, HostSession &channel);
	void handleFastChannelReply(uint32_t clientId, uint32_t envelopeVersion, const envelope_t &envelope);
	static void sendCloseFastChannel(const HostSession &channel, uint64_t attemptId);
	void fallbackToWebSocket(uint32_t clientId);
	void completeHostBind(uint32_t clientId);
	void closeHostSession(uint32_t clientId, bool notifyClose);
	uint32_t nextClientId();
	void refreshSingleSessionCache();

	bool m_initialized = false;
	bool m_inPoll = false;
	bool m_handshakeTimerActive = false;
	uint32_t m_nextClientId = 0U;

	std::map<uint32_t, HostSession> m_sessions;

	uint32_t m_singleClientId = 0U;
	HostSession *m_singleSession = nullptr;

	/** 派发中的通道可短暂存活到 JS 回调返回，destroy 仍立即关闭连接和唤醒线程。 */
	const std::shared_ptr<HostFastChannel> m_fastChannel;

	std::mutex m_directMutex;
	std::unordered_set<uint32_t> m_directDispatchClients;
	std::unordered_map<uint32_t, uint64_t> m_fastChannelAttemptIds;

	std::atomic_bool m_accepting{false};
	std::mutex m_eventMutex;
	std::atomic_bool m_hasConnectionEvents{false};
	std::deque<ConnectionEvent> m_connectionEvents;
};

#endif
