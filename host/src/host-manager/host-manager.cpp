#include "host-manager.h"
#include "protocol/wire-limits.h"
#include "host-registry/host-record.h"
#include "connect-manager/http-websocket/http-message.h"
#include "FSystem.h"
#include "application/application.h"
#include "event-manager/event-manager.h"
#include "runtime-sdk.h"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
// 元数据回调在 EM_ASM 内使用该函数，最终链接时需显式保留对应的 JS 实现。
EM_JS_DEPS(rapidlink_host_meta, "$UTF8ToString");
#else
#include "host-registry-writer.h"
#include "system-manager/system-manager.h"
#endif

namespace rapidlink
{
    namespace
    {
        std::string extractRoutePath(const std::string &uri)
        {
            const size_t q = uri.find('?');
            return (q == std::string::npos) ? uri : uri.substr(0U, q);
        }

        bool isHostDiscoveryRoute(const std::string &path)
        {
            return path == "/.rapidlink/v1/hosts" || path == "/.rapidlink/v1/info";
        }

        void attachDiscoveryCorsHeaders(const FHttpRequest &req, FHttpResponse &resp)
        {
            resp.setHeader("Access-Control-Allow-Origin", req.origin.empty() ? "*" : req.origin);
            resp.setHeader("Access-Control-Allow-Methods", "GET, OPTIONS");
            resp.setHeader("Access-Control-Allow-Headers", "Content-Type");
            resp.setHeader("Access-Control-Allow-Private-Network", "true");
            resp.setHeader("Vary", "Origin");
            resp.setHeader("Cache-Control", "no-store");
        }
    } // namespace

    FHostManager::FHostManager()
    {
#ifndef __EMSCRIPTEN__
        this->m_writer.reset(new HostRegistryWriter());
#endif
        this->m_self.processId = FSystem::GetCurrentProcessId();
        this->m_self.envelopeProtoVersion = runtime_envelope_version();
    }

    FHostManager::~FHostManager()
    {
        if (this->m_listeningEventId >= 0)
        {
            pApplication->eventManager()->removeListenerId(this->m_listeningEventId);
        }
        if (this->m_httpMsgEventId >= 0)
        {
            pApplication->eventManager()->removeListenerId(this->m_httpMsgEventId);
        }
#ifndef __EMSCRIPTEN__
        if (this->m_retryTimer)
        {
            pApplication->systemManager()->timehubService()->clearTimeout(this->m_retryTimer);
        }
#endif
    }

    void FHostManager::onInit()
    {
        this->m_listeningEventId = pApplication->eventManager()->on(
            EEventType::kConnect_Listening, reinterpret_cast<void *>(&FHostManager::onListeningEvent), this);
        this->m_httpMsgEventId = pApplication->eventManager()->on(
            EEventType::kConnect_HttpMsg, reinterpret_cast<void *>(&FHostManager::onHttpMsgEvent), this);
#ifdef __EMSCRIPTEN__
        std::lock_guard<std::mutex> lock(this->m_mutex);
        this->publishLocked();
#endif
    }

    void FHostManager::onListeningEvent(void *userData, int boundPort)
    {
        auto *manager = static_cast<FHostManager *>(userData);
        std::lock_guard<std::mutex> lock(manager->m_mutex);
        manager->m_self.hostPort = boundPort;
#ifndef __EMSCRIPTEN__
        manager->publishLocked();
#endif
    }

    void FHostManager::onHttpMsgEvent(void *userData, const FHttpRequest *req, FHttpResponse *resp)
    {
        if (!resp->handled)
        {
            static_cast<FHostManager *>(userData)->handleHttpMsg(*req, *resp);
        }
    }

    HostRecord FHostManager::hostInfo() const
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        return this->m_self;
    }

    void FHostManager::setHostType(const char *hostType)
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        this->m_self.hostType = hostType ? hostType : "";
        this->publishLocked();
    }

    bool FHostManager::setMetadata(const uint8_t *metadata, uint32_t metadataSize)
    {
        if (metadataSize > rapidlink::kMaxMetadataSize || (metadataSize > 0U && metadata == NULL))
        {
            return false;
        }
        std::lock_guard<std::mutex> lock(this->m_mutex);
        if (metadataSize == 0U)
        {
            this->m_self.metadata.clear();
        }
        else
        {
            this->m_self.metadata.assign(metadata, metadata + metadataSize);
        }
        this->publishLocked();
        return true;
    }

    void FHostManager::handleHttpMsg(const FHttpRequest &req, FHttpResponse &resp)
    {
        const std::string path = extractRoutePath(req.uri);
        if (!isHostDiscoveryRoute(path))
        {
            return;
        }

        attachDiscoveryCorsHeaders(req, resp);
        resp.handled = true;

        if (req.method == "OPTIONS")
        {
            resp.statusCode = 204U;
            resp.statusText = "No Content";
            resp.contentType.clear();
            resp.body.clear();
            return;
        }

        if (req.method == "GET")
        {
            resp.statusCode = 200U;
            resp.statusText = "OK";
            resp.contentType = "application/json; charset=utf-8";
            if (path == "/.rapidlink/v1/info")
            {
                HostRecord self = this->hostInfo();
                if (self.hostPort <= 0)
                {
                    self.hostPort = static_cast<int32_t>(req.port);
                }
                resp.body = serializeHostInfoJson(self);
            }
            else
            {
                resp.body = serializeHostListJson(this->listHosts());
            }
            return;
        }

        resp.statusCode = 405U;
        resp.statusText = "Method Not Allowed";
        resp.contentType = "text/plain; charset=utf-8";
        resp.body = "Method Not Allowed";
    }

    std::vector<HostRecord> FHostManager::listHosts()
    {
#ifdef __EMSCRIPTEN__
        return {};
#else
        auto hosts = listLiveHosts();
        std::lock_guard<std::mutex> lock(this->m_mutex);
        const auto &self = this->m_self;
        if (self.hostPort <= 0)
        {
            return hosts;
        }

        /** 端口已监听时，即使磁盘注册暂时不可用，也要按端口顺序返回自身。 */
        const auto pos = std::lower_bound(hosts.begin(), hosts.end(), self.hostPort,
                                          [](const HostRecord &host, int32_t port) { return host.hostPort < port; });
        if (pos == hosts.end() || pos->hostPort != self.hostPort)
        {
            hosts.insert(pos, self);
            this->publishLocked();
        }
        else if (!this->m_registered || pos->processId != self.processId)
        {
            *pos = self;
            this->publishLocked();
        }
        return hosts;
#endif
    }

#ifndef __EMSCRIPTEN__
    void FHostManager::retryRegistration(void *userData)
    {
        auto *manager = static_cast<FHostManager *>(userData);
        std::lock_guard<std::mutex> lock(manager->m_mutex);
        manager->m_retryTimer = 0U;
        if (!manager->m_registered)
        {
            manager->publishLocked();
        }
    }
#endif

    void FHostManager::publishLocked()
    {
#ifndef __EMSCRIPTEN__
        /** 监听后才发布。失败时最多追加两次定时重试，之后仅在发现或信息更新时补写。 */
        if (this->m_self.hostPort <= 0)
        {
            return;
        }
        this->m_registered = this->m_writer->publish(this->m_self);
        if (this->m_registered)
        {
            this->m_retryCount = 0U;
        }
        else if (!this->m_retryTimer && this->m_retryCount < 2U)
        {
            const uint32_t delayMs = this->m_retryCount++ == 0U ? 100U : 500U;
            this->m_retryTimer = pApplication->systemManager()->timehubService()->setTimeout(
                &FHostManager::retryRegistration, this, delayMs);
        }
#else
        const char *typePtr = this->m_self.hostType.c_str();
        const uint8_t *metadataPtr = this->m_self.metadata.empty() ? NULL : this->m_self.metadata.data();
        const uint32_t metadataSize = static_cast<uint32_t>(this->m_self.metadata.size());
        // clang-format off
        EM_ASM(
            {
                if (typeof globalThis.__rapidlinkOnHostMeta === "function")
                {
                    const t = UTF8ToString($0);
                    const len = $2 >>> 0;
                    const bytes = len > 0 ? new Uint8Array(HEAPU8.subarray($1, $1 + len)) : new Uint8Array(0);
                    globalThis.__rapidlinkOnHostMeta(t, bytes);
                }
            },
            typePtr, metadataPtr, metadataSize);
        // clang-format on
#endif
    }
} // namespace rapidlink
