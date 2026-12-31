#ifndef RAPIDLINK_CLIENT_HOST_CONNECTION_SERVICE_H
#define RAPIDLINK_CLIENT_HOST_CONNECTION_SERVICE_H

#include "connect-manager/connection-types.h"
#include "connection-event-queue.h"
#include "envelope.h"
#include "protocol/host-app-info.h"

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

    /** 开始接收后台连接事件并安装快通道就绪与回退回调。 */
    void init();
    /** 停止接受新事件，关闭会话并终止后台等待，避免销毁后继续投递。 */
    void destroy();

    /** 优先排空已排队的连接事件以保持顺序，剩余预算用于快速通道轮询。 */
    size_t poll(size_t maxEvents = 128U, DirectMessageFn tryDirect = nullptr, void *userData = nullptr);

    /** 主线程进入主动轮询，通知快通道暂停空闲唤醒。 */
    void beginSyncWait();
    /** 最外层同步调用返回，交由快通道恢复空闲通知。 */
    void endSyncWait();
    /** 判断是否正在快通道派发栈内，用于安排暂存消息的交付时机。 */
    bool isFastChannelDispatching() const;

    /** 用 token 关联异步握手结果。probe 仅探测宿主信息，正式连接才协商快通道。 */
    void bind(uint32_t port, uintptr_t token, bool probe = false,
              const std::vector<uint8_t> &metadata = std::vector<uint8_t>());
    /** 关闭指定宿主会话，其他连接保持在线。 */
    void close(uint32_t clientId);
    /** 根据连接状态提交一帧完整消息，快通道尚未启用时由 WebSocket 发送。 */
    bool send(uint32_t clientId, const uint8_t *data, uint32_t len, const uint8_t *payload = nullptr,
              uint32_t size = 0);

  private:
    enum class ConnectionEventType
    {
        BinaryMessage,
        Close,
    };

    /** 后台线程移交给主线程的连接事件。消息字节由队列持有，避免借用 WebSocket 接收区。 */
    struct ConnectionEvent
    {
        ConnectionEventType type = ConnectionEventType::Close;
        uint32_t clientId = 0U;
        std::vector<uint8_t> data;
    };

    /** 连接完成分为身份握手和加速通道协商。协商可回退到 WebSocket 后完成绑定。 */
    enum class BindState
    {
        /** 交换客户端身份、宿主信息和协议版本。 */
        Handshaking,
        /** 已取得宿主信息，等待加速通道就绪或确定回退。 */
        Negotiating,
        /** 绑定结果已确定，可以按协商结果处理业务消息。 */
        Bound,
    };

    /** 每条连接独立保存握手和升级进度，允许同一客户端同时连接多个同类型宿主。 */
    struct HostSession
    {
        BindState state = BindState::Handshaking;
        bool probe = false;
        /** 身份握手的截止时间。共享内存升级另有独立的超时控制。 */
        std::chrono::steady_clock::time_point handshakeDeadline;
        /** 关联发起绑定的回调，连接 ID 在握手完成前尚未交给业务层。 */
        uintptr_t bindToken = 0U;
        /** 记录对外通知状态，通道本身由 HostFastChannel 管理。 */
        bool fastChannelAnnounced = false;
        HostAppInfo appInfo;
        /** 本次升级使用的控制消息 ID，用于区分业务回复和过期的升级结果。 */
        uint64_t fastChannelAttemptId = 0ULL;
        /** 握手完成前收到的业务帧，等协议参数和绑定结果交给上层后按序投递。 */
        std::deque<std::vector<uint8_t>> earlyMessages;
        /** 首发和降版本补发共用同一份握手身份。 */
        std::shared_ptr<const std::vector<uint8_t>> initPayload;
        /** 即使已升级到共享内存，仍保留 WebSocket 处理连接生命周期和回退。 */
        std::unique_ptr<WebSocketClient> connection;
    };

    static void onFastChannelReady(void *userData, uint32_t clientId);
    static void onFastChannelFallback(void *userData, uint32_t clientId);
    static void onPollDispatch(void *userData);

    /** 在 WebSocket 线程接收事件。控制回复和有前序积压的业务帧先进入连接队列。 */
    void handleWebSocketEvent(uint32_t clientId, WebSocketClient &socket, const std::vector<uint8_t> &initPayload,
                              WebSocketClientEvent &&event);
    /** 将消息或断连事件移交主线程，避免在后台线程调用业务监听器。 */
    void enqueueEvent(ConnectionEvent &&event);
    void handleConnectionEvent(ConnectionEvent &&event);

    /** 只有已绑定且首批消息已移交的连接才能绕过连接队列，直接进入任务队列。 */
    void setDirectDispatchEnabled(uint32_t clientId, bool enabled);
    bool isDirectDispatchEnabled(uint32_t clientId);
    /** 按所属连接和升级请求 ID 识别控制回复，防止被当成业务回复。 */
    bool isFastChannelControlReply(uint32_t clientId, const uint8_t *data, uint32_t len);
    void updateHandshakeTimer();

    void checkInitTimeouts();
    /** 在控制消息专用号段分配升级请求 ID，再通过已有的 WebSocket 协商映射。 */
    void requestFastChannel(uint32_t clientId, HostSession &channel);
    void handleFastChannelReply(uint32_t clientId, uint32_t envelopeVersion, const envelope_t &envelope);
    static void sendCloseFastChannel(const HostSession &channel, uint64_t attemptId);
    /** 协商失败可回退到 WebSocket；已启用的快通道故障时结束会话。 */
    void fallbackToWebSocket(uint32_t clientId);
    /** 对仍处于协商阶段的会话只完成一次绑定，并按到达顺序移交提前收到的业务帧。 */
    void completeHostBind(uint32_t clientId);
    void closeHostSession(uint32_t clientId, bool notifyClose);
    uint32_t nextClientId();
    void refreshSingleSessionCache();

    bool m_initialized = false;
    bool m_inPoll = false;
    bool m_handshakeTimerActive = false;
    uint32_t m_nextClientId = 0U;

    /** 以客户端本地连接 ID 为键，同一宿主类型可以对应多条独立会话。 */
    std::map<uint32_t, HostSession> m_sessions;

    uint32_t m_singleClientId = 0U;
    HostSession *m_singleSession = nullptr;

    /** 派发中的通道可短暂存活到 JS 回调返回，destroy 仍立即关闭连接和唤醒线程。 */
    const std::shared_ptr<HostFastChannel> m_fastChannel;

    /** 保护后台 WebSocket 线程也会读取的直达连接集合和升级请求 ID。 */
    std::mutex m_directMutex;
    std::unordered_set<uint32_t> m_directDispatchClients;
    std::unordered_map<uint32_t, uint64_t> m_fastChannelAttemptIds;

    /** 销毁时先关闭事件入口，再回收现有连接和未派发事件。 */
    ConnectionEventQueue<ConnectionEvent> m_connectionEvents;
};

#endif
