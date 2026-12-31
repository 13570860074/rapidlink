#include "native-host-connect-service.h"
#include "protocol/wire-limits.h"
#include "application/application.h"
#include "connect-manager/host-fast-channel/host-fast-channel.h"
#include "connect-manager/http-websocket/websocket-server.h"
#include "event-manager/event-manager.h"
#include "host-manager/host-manager.h"
#include <chrono>
#include <cstring>
#include <unordered_set>
#include <vector>

namespace rapidlink
{

    FNativeHostConnectionService::FNativeHostConnectionService()
        : m_stopRequested(false), m_startupComplete(false), m_webSocketServer(nullptr)
    {
    }

    FNativeHostConnectionService::~FNativeHostConnectionService()
    {
        this->m_stopRequested.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            if (this->m_webSocketServer != nullptr)
            {
                this->m_webSocketServer->requestStop();
            }
        }
        if (this->m_thread.joinable() && this->m_thread.get_id() != std::this_thread::get_id())
        {
            this->m_thread.join();
        }
    }

    void FNativeHostConnectionService::onInit()
    {
        this->m_fastChannel.reset(new FHostFastChannel());
        this->m_stopRequested.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            this->m_startupComplete = false;
        }
        this->m_thread = std::thread(&FNativeHostConnectionService::runServerLoop, this);

        std::unique_lock<std::mutex> lock(this->m_mutex);
        this->m_readyCv.wait_for(lock, std::chrono::milliseconds(2000), [this]() {
            return this->m_startupComplete || this->m_stopRequested.load(std::memory_order_acquire);
        });
    }

    void FNativeHostConnectionService::runServerLoop()
    {
        FWebSocketServer server;
        server.onListening([this](uint32_t port) {
            pApplication->eventManager()->_emit(EEventType::kConnect_Listening, static_cast<int>(port));
            std::lock_guard<std::mutex> lock(this->m_mutex);
            this->m_startupComplete = true;
            this->m_readyCv.notify_all();
        });
        server.onClientOpen([this](uint32_t clientId) { this->handleConnected(clientId); });
        server.onClientClose([this](uint32_t clientId) { this->handleDisconnected(clientId); });
        server.onRecvBinaryMsg([this](uint32_t clientId, const uint8_t *data, uint32_t len) {
            this->handleBinaryMessage(clientId, data, len);
        });
        server.onHttpMsg([this](const FHttpRequest &req, FHttpResponse &resp) { this->handleHttpMsg(req, resp); });

        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            this->m_webSocketServer = &server;
        }

        /** 启动时只读一次在线宿主表。已注册端口直接跳过，其他占用或并发抢占计入尝试次数。 */
        std::unordered_set<uint32_t> registeredPorts;
        for (const auto &host : pApplication->hostManager()->listHosts())
        {
            registeredPorts.insert(static_cast<uint32_t>(host.hostPort));
        }

        uint32_t attempts = 0U;
        for (uint32_t port = kHostPortStart; port <= 65535U && attempts < kMaxListenAttempts; ++port)
        {
            if (this->m_stopRequested.load(std::memory_order_acquire))
            {
                break;
            }
            if (registeredPorts.count(port) != 0U)
            {
                continue;
            }
            ++attempts;
            /** 监听成功后阻塞运行事件循环，直到服务停止。 */
            if (server.listen(port))
            {
                break;
            }
        }

        std::lock_guard<std::mutex> lock(this->m_mutex);
        this->m_webSocketServer = nullptr;
        if (!this->m_startupComplete)
        {
            this->m_startupComplete = true;
            this->m_readyCv.notify_all();
        }
    }

    void FNativeHostConnectionService::closeClient(uint32_t clientId)
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        if (this->m_webSocketServer != nullptr)
        {
            this->m_webSocketServer->closeClient(clientId);
        }
    }

    int FNativeHostConnectionService::port()
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        return (this->m_webSocketServer != nullptr && this->m_webSocketServer->isOpen())
                   ? static_cast<int>(this->m_webSocketServer->port())
                   : 0;
    }

    bool FNativeHostConnectionService::poll()
    {
        return this->m_fastChannel->poll();
    }

    void FNativeHostConnectionService::beginSyncWait()
    {
        this->m_fastChannel->beginSyncWait();
    }

    bool FNativeHostConnectionService::setSyncSleeping(bool sleeping)
    {
        return this->m_fastChannel->setSyncSleeping(sleeping);
    }

    void FNativeHostConnectionService::endSyncWait()
    {
        this->m_fastChannel->endSyncWait();
    }

    bool FNativeHostConnectionService::sendBinaryParts(uint32_t clientId, const uint8_t *head, uint32_t headLen,
                                                       const uint8_t *body, uint32_t bodyLen)
    {
        if (head == nullptr || headLen == 0U || (bodyLen > 0U && body == nullptr) || headLen > kMaxWireFrameBytes ||
            bodyLen > kMaxWireFrameBytes - headLen)
        {
            return false;
        }
        const auto result = this->m_fastChannel->trySendParts(clientId, head, headLen, body, bodyLen);
        if (result != FHostFastChannel::SendResult::Inactive)
        {
            if (result == FHostFastChannel::SendResult::Failed)
            {
                // 发送可能已写入部分分片，不允许重放或留下无法收齐的请求。
                this->disconnectClient(clientId);
            }
            return result == FHostFastChannel::SendResult::Sent;
        }
        if (bodyLen == 0U)
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            return this->m_webSocketServer != nullptr && this->m_webSocketServer->sendBinary(clientId, head, headLen);
        }
        const uint32_t totalLen = headLen + bodyLen;
        std::vector<uint8_t> combined(totalLen);
        std::memcpy(combined.data(), head, headLen);
        std::memcpy(combined.data() + headLen, body, bodyLen);
        std::lock_guard<std::mutex> lock(this->m_mutex);
        return this->m_webSocketServer != nullptr &&
               this->m_webSocketServer->sendBinary(clientId, combined.data(), totalLen);
    }

    bool FNativeHostConnectionService::createFastChannel(uint32_t clientId, uint32_t envelopeVersion,
                                                         std::string &channelName)
    {
        return this->m_fastChannel->prepare(clientId, envelopeVersion, channelName);
    }

    bool FNativeHostConnectionService::isFastChannel(uint32_t id)
    {
        return m_fastChannel && m_fastChannel->isActive(id);
    }

    bool FNativeHostConnectionService::activateFastChannel(uint32_t clientId)
    {
        return this->m_fastChannel->activate(clientId);
    }

    void FNativeHostConnectionService::closeFastChannel(uint32_t clientId)
    {
        this->m_fastChannel->close(clientId);
    }

    bool FNativeHostConnectionService::supportsSyncWait() const
    {
        return true;
    }
} // namespace rapidlink
