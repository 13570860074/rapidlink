#ifndef FWEBSOCKETSERVER_H
#define FWEBSOCKETSERVER_H

#include "http-message.h"
#include "http-wheel-server.h"
#include <asio.hpp>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include <websocketpp/config/asio_no_tls.hpp>
#include <websocketpp/server.hpp>

namespace rapidlink
{

    /** 将上层使用的客户端 ID 映射到底层 WebSocket 连接。 */
    struct FWebSocketSession
    {
        /** 宿主为本次连接分配的非零 ID。 */
        uint32_t clientId;
        /** WebSocket++ 弱句柄，保存它不会延长连接的生命周期。 */
        websocketpp::connection_hdl hdl;
    };

    /**
     * 在本机回环地址的同一端口接收 WebSocket 和 HTTP 请求。
     * 上层选择候选端口并决定重试策略，本类负责绑定端口和运行事件循环。
     * 同步 XHR 由 FHttpWheelServer 处理，其余 HTTP 请求交给上层路由。
     */
    class FWebSocketServer
    {
      public:
        /** 开始接收连接时报告实际绑定的端口。 */
        using ListeningHandler = std::function<void(uint32_t port)>;
        /** 连接建立和断开时使用同一个客户端 ID。 */
        using ClientHandler = std::function<void(uint32_t clientId)>;
        /** WebSocket 与同步 XHR 共用的入站回调，data 仅在回调期间有效。 */
        using BinaryMessageHandler = std::function<void(uint32_t clientId, const uint8_t *data, uint32_t len)>;
        /** 在回调返回前将匹配路由的响应写入 resp。 */
        using HttpMsgHandler = std::function<void(const FHttpRequest &req, FHttpResponse &resp)>;

        /** 初始化 Asio 端点并注册传输层回调。 */
        FWebSocketServer();
        /** 仅由服务线程在事件循环退出后关闭监听器和连接。 */
        ~FWebSocketServer();

        FWebSocketServer(const FWebSocketServer &) = delete;
        FWebSocketServer &operator=(const FWebSocketServer &) = delete;

        /** 读取记录的端口号，当前是否正在监听由 isOpen() 判断。 */
        uint32_t port() const;

        /** 绑定 127.0.0.1 并阻塞运行事件循环，传入 0 时由系统分配端口。 */
        bool listen(uint32_t port);

        /** 可跨线程请求停止事件循环，允许在 run() 开始前调用。 */
        void requestStop();

        /** 移除指定客户端的轮询会话并请求关闭对应的 WebSocket 连接。 */
        void closeClient(uint32_t id);

        /** 优先交给同步轮询服务，否则使用 WebSocket。返回 true 表示发送请求已被接收。 */
        bool sendBinary(uint32_t id, const uint8_t *msg, uint32_t len);

        /** 服务端是否处于监听状态。 */
        bool isOpen() const;

        /** 注册监听成功回调。 */
        void onListening(ListeningHandler handler) { this->m_onListening = std::move(handler); }

        /** 注册连接建立回调，此时对应的轮询会话已创建。 */
        void onClientOpen(ClientHandler handler) { this->m_onClientOpen = std::move(handler); }

        /** 注册连接断开回调，此时对应的轮询会话已移除。 */
        void onClientClose(ClientHandler handler) { this->m_onClientClose = std::move(handler); }

        /** 注册两种传输通道共用的二进制消息回调。 */
        void onRecvBinaryMsg(BinaryMessageHandler handler) { this->m_onRecvBinaryMsg = std::move(handler); }

        /** 注册轮询路径以外的 HTTP 请求处理回调。 */
        void onHttpMsg(HttpMsgHandler handler) { this->m_onHttpMsg = std::move(handler); }

      private:
        /** 本进程内所有服务端实例共用的连接 ID 计数器。 */
        static std::atomic<uint32_t> s_nextClientId;
        /** 分配连接 ID，计数器回绕时跳过表示无效连接的 0。 */
        static uint32_t allocateClientId();
        /** 尝试连接本机回环端口以探测占用情况，最终以绑定结果为准。 */
        static bool isPortOpen(uint32_t port);

        /** 登记 WebSocket 句柄和轮询会话后通知上层。 */
        void onOpen(websocketpp::connection_hdl hdl);
        /** 按句柄移除连接记录，并结束关联的轮询。 */
        void onClose(websocketpp::connection_hdl hdl);
        /** 分派 HTTP 请求，负责发送即时响应或为挂起的轮询安排续期。 */
        void onHttp(websocketpp::connection_hdl hdl);
        /** 仅转发已登记连接的 WebSocket 二进制帧。 */
        void onMsg(websocketpp::connection_hdl hdl, websocketpp::server<websocketpp::config::asio>::message_ptr msg);
        /** 按句柄查找客户端，句柄失效或未登记时返回 0。 */
        uint32_t findClientId(websocketpp::connection_hdl hdl) const;
        /** 按客户端 ID 查找连接，未登记时返回空句柄。 */
        websocketpp::connection_hdl findHandle(uint32_t clientId) const;
        /** 将状态码、响应头和正文写入底层连接，供即时响应和延迟响应共用。 */
        void applyHttpResponse(const websocketpp::server<websocketpp::config::asio>::connection_ptr &con,
                               const FHttpResponse &resp);

      private:
        /** 绑定成功后更新为系统返回的实际端口。 */
        std::atomic<uint32_t> m_port;
        /** 保护 WebSocket 会话表，轮询会话由 m_httpWheel 独立加锁。 */
        mutable std::mutex m_mutex;
        /** 事件循环对外公布的监听状态。 */
        std::atomic<bool> m_open;
        /** 已建立的 WebSocket 连接及其客户端 ID。 */
        std::vector<FWebSocketSession> m_sessions;
        /** WebSocket 与 HTTP 共享的监听端点和事件循环。 */
        websocketpp::server<websocketpp::config::asio> m_endpoint;

        /** 上层注册的监听、连接和消息回调。 */
        ListeningHandler m_onListening;
        ClientHandler m_onClientOpen;
        ClientHandler m_onClientClose;
        BinaryMessageHandler m_onRecvBinaryMsg;
        HttpMsgHandler m_onHttpMsg;

        /** 管理同步 XHR 的等待项和下行队列。 */
        FHttpWheelServer m_httpWheel;
    };

} // namespace rapidlink

#endif
