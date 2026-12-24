#include "websocket-server.h"

#ifndef _WIN32
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace runtime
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

        timeval tv = {};
        tv.tv_sec = 0;
        tv.tv_usec = 15000;

#ifdef _WIN32
        const int sel = ::select(0, NULL, &wfds, &efds, &tv);
#else
        const int sel = ::select(fd + 1, NULL, &wfds, &efds, &tv);
#endif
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
        : m_port(0U), m_bOpen(false)
    {
        this->m_endpoint.clear_access_channels(websocketpp::log::alevel::all);
        this->m_endpoint.set_error_channels(websocketpp::log::elevel::none);
        this->m_endpoint.init_asio();

#ifdef _WIN32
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
        this->m_endpoint.set_reuse_addr(true);
#endif

        this->m_endpoint.set_open_handler(std::bind(&FWebSocketServer::onOpen, this, std::placeholders::_1));
        this->m_endpoint.set_message_handler(std::bind(&FWebSocketServer::onMsg, this, std::placeholders::_1, std::placeholders::_2));
        this->m_endpoint.set_close_handler(std::bind(&FWebSocketServer::onClose, this, std::placeholders::_1));
        this->m_endpoint.set_http_handler(std::bind(&FWebSocketServer::onHttp, this, std::placeholders::_1));
    }

    FWebSocketServer::~FWebSocketServer()
    {
        this->close();

        std::lock_guard<std::mutex> lock(this->m_mutex);
        for (size_t i = 0U; i < this->m_clientConnects.size(); ++i)
        {
            delete this->m_clientConnects[i];
        }
        this->m_clientConnects.clear();
    }

    uint32_t FWebSocketServer::findClientId(websocketpp::connection_hdl hdl) const
    {
        const void *raw = hdl.lock().get();
        if (raw == NULL)
        {
            return 0U;
        }
        std::lock_guard<std::mutex> lock(this->m_mutex);
        for (size_t i = 0U; i < this->m_clientConnects.size(); ++i)
        {
            if (this->m_clientConnects[i]->hdl.lock().get() == raw)
            {
                return this->m_clientConnects[i]->id;
            }
        }
        return 0U;
    }

    void FWebSocketServer::onOpen(websocketpp::connection_hdl hdl)
    {
        const uint32_t clientId = allocateClientId();
        FWebSocketClientConnect *pClient = new FWebSocketClientConnect();
        pClient->id = clientId;
        pClient->hdl = hdl;
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            this->m_clientConnects.push_back(pClient);
        }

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
            for (size_t i = 0U; i < this->m_clientConnects.size(); ++i)
            {
                if (this->m_clientConnects[i]->hdl.lock().get() == raw)
                {
                    FWebSocketClientConnect *pClient = this->m_clientConnects[i];
                    clientId = pClient->id;
                    this->m_clientConnects.erase(this->m_clientConnects.begin() + static_cast<std::ptrdiff_t>(i));
                    delete pClient;
                    break;
                }
            }
        }

        if (clientId != 0U && this->m_onClientClose)
        {
            this->m_onClientClose(clientId);
        }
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
        if (this->m_onHttpMsg)
        {
            this->m_onHttpMsg(req, resp);
        }

        for (size_t i = 0U; i < resp.headers.size(); ++i)
        {
            con->replace_header(resp.headers[i].first, resp.headers[i].second);
        }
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
        }
        con->set_status(static_cast<websocketpp::http::status_code::value>(resp.statusCode));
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

    void FWebSocketServer::setPort(uint32_t port)
    {
        this->m_port.store(port, std::memory_order_release);
    }

    bool FWebSocketServer::listen(uint32_t port)
    {
        if (port > 65535U || (port > 0U && isPortOpen(port)))
        {
            return false;
        }

        this->m_port.store(port, std::memory_order_release);

        const asio::ip::tcp::endpoint endpoint(asio::ip::address_v4::loopback(), static_cast<unsigned short>(port));
        websocketpp::lib::error_code listenEc;
        this->m_endpoint.listen(endpoint, listenEc);
        if (listenEc)
        {
            this->m_port.store(0U, std::memory_order_release);
            return false;
        }

        websocketpp::lib::asio::error_code locEc;
        const auto localEp = this->m_endpoint.get_local_endpoint(locEc);
        if (!locEc && localEp.port() != 0U)
        {
            this->m_port.store(static_cast<uint32_t>(localEp.port()), std::memory_order_release);
        }

        try
        {
            this->m_endpoint.start_accept();
            this->m_bOpen.store(true, std::memory_order_release);

            if (this->m_onListening)
            {
                this->m_onListening(this->port());
            }

            this->m_endpoint.run();
            this->m_bOpen.store(false, std::memory_order_release);
            return true;
        }
        catch (...)
        {
            this->m_bOpen.store(false, std::memory_order_release);
        }
        return false;
    }

    void FWebSocketServer::close()
    {
        this->m_bOpen.store(false, std::memory_order_release);
        try
        {
            websocketpp::lib::error_code ec;
            this->m_endpoint.stop_listening(ec);

            std::vector<websocketpp::connection_hdl> hdls;
            {
                std::lock_guard<std::mutex> lock(this->m_mutex);
                hdls.reserve(this->m_clientConnects.size());
                for (size_t i = 0U; i < this->m_clientConnects.size(); ++i)
                {
                    hdls.push_back(this->m_clientConnects[i]->hdl);
                }
            }
            for (size_t i = 0U; i < hdls.size(); ++i)
            {
                this->m_endpoint.close(hdls[i], websocketpp::close::status::normal, "", ec);
            }
            this->m_endpoint.stop();
        }
        catch (...)
        {
        }
    }

    void FWebSocketServer::closeClient(uint32_t id)
    {
        websocketpp::connection_hdl target;
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            for (size_t i = 0U; i < this->m_clientConnects.size(); ++i)
            {
                if (this->m_clientConnects[i]->id == id)
                {
                    target = this->m_clientConnects[i]->hdl;
                    break;
                }
            }
        }
        if (target.expired())
        {
            return;
        }
        websocketpp::lib::error_code ec;
        this->m_endpoint.close(target, websocketpp::close::status::policy_violation, "Invalid handshake", ec);
    }

    bool FWebSocketServer::sendBinaryMsg(uint32_t id, const uint8_t *msg, uint32_t len)
    {
        if (msg == NULL || len == 0U)
        {
            return false;
        }
        websocketpp::connection_hdl target;
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            for (size_t i = 0U; i < this->m_clientConnects.size(); ++i)
            {
                if (this->m_clientConnects[i]->id == id)
                {
                    target = this->m_clientConnects[i]->hdl;
                    break;
                }
            }
        }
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
        return this->m_bOpen.load(std::memory_order_acquire);
    }

} // namespace runtime
