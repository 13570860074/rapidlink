#ifndef FWEBSOCKETSERVER_H
#define FWEBSOCKETSERVER_H

#include "connect-manager/http-message.h"
#include <asio.hpp>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include <websocketpp/config/asio_no_tls.hpp>
#include <websocketpp/server.hpp>

namespace runtime
{

    struct FWebSocketClientConnect
    {
        uint32_t id = 0U;
        websocketpp::connection_hdl hdl;
    };

    /**
     * 纯传输层本机回环 WebSocket + 同端口 HTTP 服务端（零业务路由与发现逻辑耦合）：
     * 1. 每条 WebSocket 监听端口（127.0.0.1:port）均原生承载同端口 HTTP 请求；
     * 2. 提供 isPortOpen 端口占用探测，配合连接层循环查找未开启端口完成绑定；
     * 3. 所有入站 HTTP 请求统一转换为 FHttpRequest 并通过 onHttpMsg 抛出，由上层业务模块填充 FHttpResponse。
     */
    class FWebSocketServer
    {
    public:
        using ListeningHandler = std::function<void(uint32_t port)>;
        using ClientHandler = std::function<void(uint32_t clientId)>;
        using BinaryMessageHandler = std::function<void(uint32_t clientId, const uint8_t *data, uint32_t len)>;
        using HttpMsgHandler = std::function<void(const FHttpRequest &req, FHttpResponse &resp)>;

        FWebSocketServer();
        ~FWebSocketServer();

        FWebSocketServer(const FWebSocketServer &) = delete;
        FWebSocketServer &operator=(const FWebSocketServer &) = delete;

        /** 检测本机 127.0.0.1:port 是否已处于开启监听状态 */
        static bool isPortOpen(uint32_t port);

        uint32_t port() const;
        void setPort(uint32_t port);

        /** 绑定本机 127.0.0.1:port（同端口提供 WebSocket 与 HTTP）并阻塞运行事件循环；若端口已开启或绑定失败则返回 false */
        bool listen(uint32_t port);

        /** 停止监听并主动关闭所有客户端连接 */
        void close();

        /** 关闭客户端 */
        void closeClient(uint32_t id);

        /** 发送二进制数据 */
        bool sendBinaryMsg(uint32_t id, const uint8_t *msg, uint32_t len);

        /** 端口是否打开 */
        bool isOpen() const;

        /** 监听到聆听端口事件 */
        void onListening(ListeningHandler handler) { this->m_onListening = std::move(handler); }

        /** 监听到客户端打开事件 */
        void onClientOpen(ClientHandler handler) { this->m_onClientOpen = std::move(handler); }

        /** 监听到客户端关闭实现 */
        void onClientClose(ClientHandler handler) { this->m_onClientClose = std::move(handler); }

        /** 接收到二进制消息 */
        void onRecvBinaryMsg(BinaryMessageHandler handler) { this->m_onRecvBinaryMsg = std::move(handler); }
        
        /** 监听到 http 消息 */
        void onHttpMsg(HttpMsgHandler handler) { this->m_onHttpMsg = std::move(handler); }

    private:
        static std::atomic<uint32_t> s_nextClientId;
        static uint32_t allocateClientId();

        void onOpen(websocketpp::connection_hdl hdl);
        void onClose(websocketpp::connection_hdl hdl);
        void onHttp(websocketpp::connection_hdl hdl);
        void onMsg(websocketpp::connection_hdl hdl, websocketpp::server<websocketpp::config::asio>::message_ptr msg);
        uint32_t findClientId(websocketpp::connection_hdl hdl) const;

    private:
        std::atomic<uint32_t> m_port;
        mutable std::mutex m_mutex;
        std::atomic<bool> m_bOpen;
        std::vector<FWebSocketClientConnect *> m_clientConnects;
        websocketpp::server<websocketpp::config::asio> m_endpoint;

        ListeningHandler m_onListening;
        ClientHandler m_onClientOpen;
        ClientHandler m_onClientClose;
        BinaryMessageHandler m_onRecvBinaryMsg;
        HttpMsgHandler m_onHttpMsg;
    };

} // namespace runtime

#endif
