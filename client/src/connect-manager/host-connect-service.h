#ifndef RAPIDLINK_CLIENT_HOST_CONNECTION_SERVICE_H
#define RAPIDLINK_CLIENT_HOST_CONNECTION_SERVICE_H

#include "connect-manager/host-fast-channel/host-fast-channel.h"
#include "connect-manager/websocket/websocket-client.h"
#include "envelope.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

/** 宿主初始化握手返回的运行信息 */
struct HostAppInfo
{
	/** 协商后的 Envelope 协议版本 */
	uint32_t envelopeProtoVersion = 0U;
	/** 宿主监听端口 */
	int32_t hostPort = 0;
	/** 宿主类型标识 */
	std::string hostType;
	/** 宿主进程 ID */
	uint32_t processId = 0U;
	/** 宿主所属多租户隔离域 */
	std::string domain = "default";
	/** 宿主自定义元数据 */
	std::vector<uint8_t> hostData;
};

/**
 * 客户端侧宿主连接服务（与 host 侧 FHostConnectService 对称）：
 * 1. 维护 WebSocket 控制面连接与 core 标准 UTF-8 JSON 控制握手协商；
 * 2. 协调 HostFastChannel 完成每连接独占 64MB 共享内存加速通道升级与回退；
 * 3. 已就绪连接的业务消息由工作线程直推 EventManager -> TaskManager（单级队列）。
 */
class HostConnectionService
{
public:
	HostConnectionService();
	~HostConnectionService();

	HostConnectionService(const HostConnectionService &) = delete;
	HostConnectionService &operator=(const HostConnectionService &) = delete;

	void init();
	void destroy();

	size_t poll(size_t maxEvents = 128U, HostFastChannel::DirectMessageFn tryDirect = nullptr, void *userData = nullptr);

	void beginSyncWait();
	void endSyncWait();
	bool isFastChannelDispatching() const;

	void bind(uint32_t port, uintptr_t token, bool probe = false);
	void close(uint32_t clientId);
	bool send(uint32_t clientId, const uint8_t *data, uint32_t len);

private:
	enum class ControlEventType
	{
		HandshakeMessage,
		Close,
	};

	struct ControlEvent
	{
		ControlEventType type = ControlEventType::Close;
		uint32_t clientId = 0U;
		std::vector<uint8_t> data;
	};

	struct HostChannel
	{
		uint32_t clientId = 0U;
		bool ready = false;
		bool probe = false;
		std::chrono::steady_clock::time_point deadline;
		uintptr_t bindToken = 0U;
		bool bindCompleted = false;
		bool fastChannelActive = false;
		HostAppInfo appInfo;
		uint32_t envelopeVersion = 0U;
		uint64_t fastChannelAttempt = 0ULL;
		std::unique_ptr<WebSocketClient> connection;
	};

	static void onFastChannelReady(void *userData, uint32_t clientId);
	static void onFastChannelFallback(void *userData, uint32_t clientId);
	static void onPollDispatch(void *userData);

	void handleWebSocketEvent(uint32_t clientId, WebSocketClient *ws, WebSocketClientEvent &&event);
	void enqueueControl(ControlEvent &&event);
	void handleControlEvent(const ControlEvent &event);

	void setDirectMsgEnabled(uint32_t clientId, bool enabled);
	bool isDirectMsgEnabled(uint32_t clientId);
	void updateHandshakeTimer();

	void checkInitTimeouts();
	void requestFastChannel(uint32_t clientId);
	void handleFastChannelReply(uint32_t clientId, const envelope_t &envelope);
	void fallbackToWebSocket(uint32_t clientId);
	void completeHostBind(uint32_t clientId);
	void failHost(uint32_t clientId, bool notifyClose);
	uint32_t nextClientId();
	void refreshSingleHostCache();

	bool m_initialized = false;
	bool m_inPoll = false;
	bool m_handshakeTimerActive = false;
	uint32_t m_nextClientId = 0U;

	std::map<uint32_t, HostChannel> m_hosts;

	uint32_t m_singleClientId = 0U;
	HostChannel *m_singleHost = nullptr;

	std::unique_ptr<HostFastChannel> m_fastChannel;

	std::mutex m_directMutex;
	std::unordered_set<uint32_t> m_directMsgClients;

	std::atomic_bool m_accepting{false};
	std::mutex m_controlMutex;
	std::atomic_bool m_hasControlEvents{false};
	std::deque<ControlEvent> m_controlEvents;
};

#endif
