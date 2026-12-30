#include "websocket-server.h"
#include "protocol/wire-limits.h"

#ifndef _WIN32
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace rapidlink
{
    std::atomic<uint32_t> FWebSocketServer::s_nextClientId(0U);

    uint32_t FWebSocketServer::allocateClientId()
    {
        uint32_t id = s_nextClientId.fetch_add(1U, std::memory_order_relaxed) + 1U;
        if (id == 0U)
        {
            id = s_nextClientId.fetch_add(1U, std::memory_order_relaxed) + 1U;
        }
        return id;
    }

    bool FWebSocketServer::isPortOpen(uint32_t port)
    {
        if (port == 0U || port > 65535U)
        {
            return false;
        }

#ifdef _WIN32
        SOCKET fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd == INVALID_SOCKET)
        {
            return false;
        }
        u_long nonBlocking = 1UL;
        (void)::ioctlsocket(fd, FIONBIO, &nonBlocking);
#else
        int fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd < 0)
        {
            return false;
        }
        const int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags >= 0)
        {
            (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        }
#endif

        sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<uint16_t>(port));
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

        const int rc = ::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr));
        if (rc == 0)
        {
#ifdef _WIN32
            ::closesocket(fd);
#else
            ::close(fd);
#endif
            return true;
        }

#ifdef _WIN32
        const int err = ::WSAGetLastError();
        const bool inProgress = (err == WSAEWOULDBLOCK || err == WSAEINPROGRESS);
#else
        const int err = errno;
        const bool inProgress = (err == EINPROGRESS || err == EALREADY);
#endif
        if (!inProgress)
        {
#ifdef _WIN32
            ::closesocket(fd);
#else
            ::close(fd);
#endif
            return false;
        }

        fd_set wfds;
        fd_set efds;
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        FD_SET(fd, &wfds);
        FD_SET(fd, &efds);

        /** 15 毫秒仅用于探测候选端口是否已有监听者。 */
        timeval tv = {};
        tv.tv_sec = 0;
        tv.tv_usec = 15000;

#ifdef _WIN32
        const int sel = ::select(0, NULL, &wfds, &efds, &tv);
#else
        const int sel = ::select(fd + 1, NULL, &wfds, &efds, &tv);
#endif
        /** 非阻塞连接失败时也可能变为可写，需通过 SO_ERROR 确认连接结果。 */
        bool open = false;
        if (sel > 0 && FD_ISSET(fd, &wfds) && !FD_ISSET(fd, &efds))
        {
            int soError = 0;
#ifdef _WIN32
            int optLen = static_cast<int>(sizeof(soError));
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&soError), &optLen) == 0)
            {
                open = (soError == 0);
            }
#else
            socklen_t optLen = static_cast<socklen_t>(sizeof(soError));
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soError, &optLen) == 0)
            {
                open = (soError == 0);
            }
#endif
        }

#ifdef _WIN32
        ::closesocket(fd);
#else
        ::close(fd);
#endif
        return open;
    }

    FWebSocketServer::FWebSocketServer()
        : m_port(0U), m_open(false)
    {
        this->m_endpoint.clear_access_channels(websocketpp::log::alevel::all);
        this->m_endpoint.set_error_channels(websocketpp::log::elevel::none);
        this->m_endpoint.set_max_message_size(kMaxWireFrameBytes);
        this->m_endpoint.set_max_http_body_size(kMaxWireFrameBytes);
        this->m_endpoint.init_asio();

#ifdef _WIN32
        /** Windows 在绑定前请求独占地址，避免其他套接字复用同一监听端口。 */
        this->m_endpoint.set_reuse_addr(false);
        this->m_endpoint.set_tcp_pre_bind_handler(
            [](websocketpp::lib::shared_ptr<asio::ip::tcp::acceptor> acceptor) -> websocketpp::lib::error_code
            {
                if (acceptor && acceptor->is_open())
                {
                    BOOL exclusive = TRUE;
                    (void)::setsockopt(
                        acceptor->native_handle(),
                        SOL_SOCKET,
                        SO_EXCLUSIVEADDRUSE,
                        reinterpret_cast<const char *>(&exclusive),
                        static_cast<int>(sizeof(exclusive)));
                }
                return websocketpp::lib::error_code();
            });
#else
        /** 允许服务重启时重新绑定仍有旧连接处于 TIME_WAIT 的地址。 */
        this->m_endpoint.set_reuse_addr(true);
#endif

        this->m_endpoint.set_open_handler(std::bind(&FWebSocketServer::onOpen, this, std::placeholders::_1));
        this->m_endpoint.set_message_handler(std::bind(&FWebSocketServer::onMsg, this, std::placeholders::_1, std::placeholders::_2));
        this->m_endpoint.set_close_handler(std::bind(&FWebSocketServer::onClose, this, std::placeholders::_1));
        this->m_endpoint.set_http_handler(std::bind(&FWebSocketServer::onHttp, this, std::placeholders::_1));
    }

    void FWebSocketServer::requestStop()
    {
        /** WebSocket++ 的 stop() 只唤醒并停止 Asio 事件循环。监听器由服务线程独占。 */
        this->m_endpoint.stop();
    }

    websocketpp::connection_hdl FWebSocketServer::findHandle(uint32_t clientId) const
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        for (const auto &session : this->m_sessions)
        {
            if (session.clientId == clientId) return session.hdl;
        }
        return {};
    }

    uint32_t FWebSocketServer::findClientId(websocketpp::connection_hdl hdl) const
    {
        const void *raw = hdl.lock().get();
        if (raw == NULL)
        {
            return 0U;
        }
        std::lock_guard<std::mutex> lock(this->m_mutex);
        for (const auto &session : this->m_sessions)
        {
            if (session.hdl.lock().get() == raw) return session.clientId;
        }
        return 0U;
    }

    void FWebSocketServer::onOpen(websocketpp::connection_hdl hdl)
    {
        const uint32_t clientId = allocateClientId();
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            this->m_sessions.push_back({clientId, hdl});
        }
        this->m_httpWheel.addClient(clientId);

        if (this->m_onClientOpen)
        {
            this->m_onClientOpen(clientId);
        }
    }

    void FWebSocketServer::onClose(websocketpp::connection_hdl hdl)
    {
        const void *raw = hdl.lock().get();
        uint32_t clientId = 0U;
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            for (auto it = this->m_sessions.begin(); it != this->m_sessions.end(); ++it)
            {
                if (it->hdl.lock().get() == raw)
                {
                    clientId = it->clientId;
                    this->m_sessions.erase(it);
                    break;
                }
            }
        }

        if (clientId != 0U)
        {
            this->m_httpWheel.removeClient(clientId);
            if (this->m_onClientClose)
            {
                this->m_onClientClose(clientId);
            }
        }
    }

    void FWebSocketServer::applyHttpResponse(
        const websocketpp::server<websocketpp::config::asio>::connection_ptr &con,
        const FHttpResponse &resp)
    {
        for (size_t i = 0U; i < resp.headers.size(); ++i)
        {
            con->replace_header(resp.headers[i].first, resp.headers[i].second);
        }
        con->replace_header("Connection", "close");
        if (!resp.contentType.empty() && resp.statusCode != 204U)
        {
            con->replace_header("Content-Type", resp.contentType);
        }
        if (resp.statusCode == 204U)
        {
            con->set_body(std::string());
        }
        else
        {
            con->set_body(resp.body);
            if (resp.body.empty())
            {
                /** 空轮询响应显式声明长度，让浏览器能识别本轮响应已结束。 */
                con->replace_header("Content-Length", "0");
            }
        }
        con->set_status(static_cast<websocketpp::http::status_code::value>(resp.statusCode));
    }

    void FWebSocketServer::onHttp(websocketpp::connection_hdl hdl)
    {
        websocketpp::lib::error_code ec;
        auto con = this->m_endpoint.get_con_from_hdl(hdl, ec);
        if (ec || !con)
        {
            return;
        }

        FHttpRequest req;
        req.port = this->port();
        req.method = con->get_request().get_method();
        req.uri = con->get_request().get_uri();
        req.origin = con->get_request_header("Origin");
        req.contentType = con->get_request_header("Content-Type");
        req.body = con->get_request_body();
        const auto &rawHeaders = con->get_request().get_headers();
        for (auto it = rawHeaders.begin(); it != rawHeaders.end(); ++it)
        {
            req.headers.push_back(std::make_pair(it->first, it->second));
        }

        FHttpResponse resp;
        if (FHttpWheelServer::isWheelRoute(req.uri))
        {
            const std::string reqOrigin = req.origin;
            auto timer = std::make_shared<asio::steady_timer>(this->m_endpoint.get_io_service());
            uint64_t deferToken = 0ULL;
            uint32_t wheelClientId = 0U;

            /** 下行帧可能来自其他线程，将定时器取消和 HTTP 回写统一投递到 Asio 事件循环。 */
            auto deferFn = [this, con, reqOrigin, timer](uint16_t statusCode, std::string &&body)
            {
                std::shared_ptr<std::string> bodyPtr = std::make_shared<std::string>(std::move(body));
                this->m_endpoint.get_io_service().post(
                    [this, con, reqOrigin, timer, statusCode, bodyPtr]()
                    {
                        asio::error_code cancelEc;
                        timer->cancel(cancelEc);

                        FHttpResponse deferredResp;
                        FHttpWheelServer::attachCorsHeaders(reqOrigin, deferredResp);
                        deferredResp.statusCode = statusCode;
                        deferredResp.contentType = (statusCode == 200U)
                                                       ? "text/plain; charset=x-user-defined"
                                                       : "text/plain; charset=utf-8";
                        deferredResp.body = std::move(*bodyPtr);
                        this->applyHttpResponse(con, deferredResp);
                        websocketpp::lib::error_code connEc;
                        con->send_http_response(connEc);
                    });
            };

            if (this->m_httpWheel.handleHttp(req, resp, std::move(deferFn), deferToken, wheelClientId, this->m_onRecvBinaryMsg))
            {
                con->defer_http_response();
                /** 10 秒只限定单轮 HTTP 挂起时间。浏览器续轮询时，同步调用仍在等待。 */
                timer->expires_after(std::chrono::seconds(10));
                timer->async_wait(
                    [this, wheelClientId, deferToken](const asio::error_code &waitEc)
                    {
                        if (!waitEc)
                        {
                            this->m_httpWheel.expireDeferred(wheelClientId, deferToken);
                        }
                    });
                return;
            }

            this->applyHttpResponse(con, resp);
            return;
        }

        if (this->m_onHttpMsg)
        {
            this->m_onHttpMsg(req, resp);
        }
        this->applyHttpResponse(con, resp);
    }

    void FWebSocketServer::onMsg(websocketpp::connection_hdl hdl, websocketpp::server<websocketpp::config::asio>::message_ptr msg)
    {
        if (msg->get_opcode() != websocketpp::frame::opcode::value::BINARY || !this->m_onRecvBinaryMsg)
        {
            return;
        }
        const uint32_t clientId = this->findClientId(hdl);
        if (clientId == 0U)
        {
            return;
        }
        const std::string &payload = msg->get_payload();
        this->m_onRecvBinaryMsg(clientId, reinterpret_cast<const uint8_t *>(payload.data()), static_cast<uint32_t>(payload.size()));
    }

    uint32_t FWebSocketServer::port() const
    {
        return this->m_port.load(std::memory_order_acquire);
    }

    bool FWebSocketServer::listen(uint32_t port)
    {
        if (port > 65535U || (port > 0U && isPortOpen(port)))
        {
            return false;
        }

        this->m_httpWheel.clear();
        this->m_port.store(port, std::memory_order_release);

        const asio::ip::tcp::endpoint endpoint(asio::ip::address_v4::loopback(), static_cast<unsigned short>(port));
        websocketpp::lib::error_code listenEc;
        this->m_endpoint.listen(endpoint, listenEc);
        if (listenEc)
        {
            this->m_port.store(0U, std::memory_order_release);
            return false;
        }

        /** 当调用方传入端口 0 时，需要回读系统分配的端口供上层发布。 */
        websocketpp::lib::asio::error_code locEc;
        const auto localEp = this->m_endpoint.get_local_endpoint(locEc);
        if (!locEc && localEp.port() != 0U)
        {
            this->m_port.store(static_cast<uint32_t>(localEp.port()), std::memory_order_release);
        }

        try
        {
            this->m_endpoint.start_accept();
            this->m_open.store(true, std::memory_order_release);

            if (this->m_onListening)
            {
                this->m_onListening(this->port());
            }

            this->m_endpoint.run();
            this->m_open.store(false, std::memory_order_release);
            return true;
        }
        catch (...)
        {
            this->m_open.store(false, std::memory_order_release);
        }
        return false;
    }

    FWebSocketServer::~FWebSocketServer()
    {
        /** run() 已返回，handle_accept 不会再与 stop_listening 并发操作同一个 acceptor。 */
        this->m_httpWheel.clear();
        try
        {
            websocketpp::lib::error_code ec;
            this->m_endpoint.stop_listening(ec);

            /** 锁内只复制句柄，锁外关闭连接，避免与移除会话的回调争用同一把锁。 */
            std::vector<websocketpp::connection_hdl> hdls;
            {
                std::lock_guard<std::mutex> lock(this->m_mutex);
                hdls.reserve(this->m_sessions.size());
                for (const auto &session : this->m_sessions)
                {
                    hdls.push_back(session.hdl);
                }
            }
            for (size_t i = 0U; i < hdls.size(); ++i)
            {
                this->m_endpoint.close(hdls[i], websocketpp::close::status::normal, "", ec);
            }
        }
        catch (...)
        {
        }
    }

    void FWebSocketServer::closeClient(uint32_t id)
    {
        this->m_httpWheel.removeClient(id);
        const auto target = this->findHandle(id);
        if (target.expired())
        {
            return;
        }
        websocketpp::lib::error_code ec;
        this->m_endpoint.close(target, websocketpp::close::status::normal, "Connection closed", ec);
    }

    bool FWebSocketServer::sendBinary(uint32_t id, const uint8_t *msg, uint32_t len)
    {
        if (msg == NULL || len == 0U || len > kMaxWireFrameBytes)
        {
            return false;
        }
        /** 轮询服务接收后即完成本次提交，避免同一帧再经 WebSocket 发送。 */
        if (this->m_httpWheel.tryEnqueueOutbound(id, msg, len))
        {
            return true;
        }
        const auto target = this->findHandle(id);
        if (target.expired())
        {
            return false;
        }
        websocketpp::lib::error_code ec;
        this->m_endpoint.send(target, msg, len, websocketpp::frame::opcode::value::BINARY, ec);
        return !ec;
    }

    bool FWebSocketServer::isOpen() const
    {
        return this->m_open.load(std::memory_order_acquire);
    }

} // namespace rapidlink
