#include "runtime-host-service.h"
#include "FSystem.h"
#include "application/application.h"
#include "event-manager/event-manager.h"
#include "runtime-sdk.h"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace runtime
{
namespace
{
    std::string extractRoutePath(const std::string &uri)
    {
        const size_t q = uri.find('?');
        return (q == std::string::npos) ? uri : uri.substr(0U, q);
    }

    int hexNibble(char ch)
    {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    }

    std::string urlDecodeComponent(const std::string &raw)
    {
        std::string out;
        out.reserve(raw.size());
        for (size_t i = 0U; i < raw.size(); ++i)
        {
            const char ch = raw[i];
            if (ch == '+')
            {
                out.push_back(' ');
            }
            else if (ch == '%' && i + 2U < raw.size())
            {
                const int hi = hexNibble(raw[i + 1U]);
                const int lo = hexNibble(raw[i + 2U]);
                if (hi >= 0 && lo >= 0)
                {
                    out.push_back(static_cast<char>((hi << 4) | lo));
                    i += 2U;
                    continue;
                }
                out.push_back(ch);
            }
            else
            {
                out.push_back(ch);
            }
        }
        return out;
    }

    bool extractQueryParam(const std::string &uri, const std::string &paramKey, std::string &outValue)
    {
        const size_t q = uri.find('?');
        if (q == std::string::npos || q + 1U >= uri.size())
        {
            return false;
        }
        size_t pos = q + 1U;
        while (pos < uri.size())
        {
            const size_t amp = uri.find('&', pos);
            const size_t end = (amp == std::string::npos) ? uri.size() : amp;
            const size_t eq = uri.find('=', pos);
            if (eq != std::string::npos && eq < end)
            {
                const std::string k = urlDecodeComponent(uri.substr(pos, eq - pos));
                if (k == paramKey)
                {
                    outValue = urlDecodeComponent(uri.substr(eq + 1U, end - eq - 1U));
                    return true;
                }
            }
            if (amp == std::string::npos)
            {
                break;
            }
            pos = amp + 1U;
        }
        return false;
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
}

    FRuntimeHostService::FRuntimeHostService(
        const std::string &initialHostType,
        const std::string &initialDomain,
        const std::vector<uint8_t> &initialHostData)
        : m_hostType(initialHostType),
          m_domain(rapidlink::normalizeDomain(initialDomain)),
          m_hostData(initialHostData),
          m_boundPort(0),
          m_listeningEventId(-1),
          m_httpMsgEventId(-1)
    {
#ifndef __EMSCRIPTEN__
        this->m_writer.setEnvelopeVersion(runtime_envelope_version());
        this->m_writer.setDomain(this->m_domain);
        if (!this->m_hostType.empty())
        {
            this->m_writer.setHostType(this->m_hostType);
        }
        if (!this->m_hostData.empty())
        {
            this->m_writer.setHostData(this->m_hostData.data(), static_cast<uint32_t>(this->m_hostData.size()));
        }
#endif
    }

    FRuntimeHostService::~FRuntimeHostService()
    {
        if (pApplication != NULL && pApplication->eventManager() != NULL)
        {
            if (this->m_listeningEventId >= 0)
            {
                pApplication->eventManager()->removeListenerId(this->m_listeningEventId);
                this->m_listeningEventId = -1;
            }
            if (this->m_httpMsgEventId >= 0)
            {
                pApplication->eventManager()->removeListenerId(this->m_httpMsgEventId);
                this->m_httpMsgEventId = -1;
            }
        }
        this->close();
    }

    void FRuntimeHostService::onInit()
    {
        if (pApplication != NULL && pApplication->eventManager() != NULL)
        {
            this->m_listeningEventId = pApplication->eventManager()->on(
                EEventType::kConnect_Listening,
                reinterpret_cast<void *>(&FRuntimeHostService::onListeningEvent),
                this);
            this->m_httpMsgEventId = pApplication->eventManager()->on(
                EEventType::kConnect_HttpMsg,
                reinterpret_cast<void *>(&FRuntimeHostService::onHttpMsgEvent),
                this);
        }
#ifndef __EMSCRIPTEN__
        this->m_writer.setEnvelopeVersion(runtime_envelope_version());
        this->m_writer.sync();
#else
        std::lock_guard<std::mutex> lock(this->m_mutex);
        this->notifyWasmHostMetaLocked();
#endif
    }

    void FRuntimeHostService::close()
    {
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            this->m_boundPort = 0;
        }
#ifndef __EMSCRIPTEN__
        this->m_writer.close();
#endif
    }

    void FRuntimeHostService::onListeningEvent(void *userData, int boundPort)
    {
        FRuntimeHostService *self = static_cast<FRuntimeHostService *>(userData);
        if (self != NULL)
        {
            self->setPort(boundPort);
        }
    }

    void FRuntimeHostService::onHttpMsgEvent(void *userData, const FHttpRequest *req, FHttpResponse *resp)
    {
        FRuntimeHostService *self = static_cast<FRuntimeHostService *>(userData);
        if (self != NULL && req != NULL && resp != NULL && !resp->handled)
        {
            self->handleHttpMsg(*req, *resp);
        }
    }

    std::string FRuntimeHostService::hostType() const
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        return this->m_hostType;
    }

    void FRuntimeHostService::setHostType(const char *hostType)
    {
        const std::string nextType = (hostType == NULL) ? "" : hostType;
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            this->m_hostType = nextType;
            this->notifyWasmHostMetaLocked();
        }
#ifndef __EMSCRIPTEN__
        this->m_writer.setHostType(nextType);
#endif
    }

    std::string FRuntimeHostService::domain() const
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        return this->m_domain;
    }

    void FRuntimeHostService::setDomain(const char *domain)
    {
        const std::string nextDomain = rapidlink::normalizeDomain(domain == NULL ? "" : domain);
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            this->m_domain = nextDomain;
            this->notifyWasmHostMetaLocked();
        }
#ifndef __EMSCRIPTEN__
        this->m_writer.setDomain(nextDomain);
#endif
    }

    std::vector<uint8_t> FRuntimeHostService::hostData() const
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        return this->m_hostData;
    }

    bool FRuntimeHostService::setHostData(const uint8_t *data, uint32_t len)
    {
        if (len > rapidlink::kMaxHostDataSize || (len > 0U && data == NULL))
        {
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            if (len == 0U)
            {
                this->m_hostData.clear();
            }
            else
            {
                this->m_hostData.assign(data, data + len);
            }
            this->notifyWasmHostMetaLocked();
        }
#ifndef __EMSCRIPTEN__
        return this->m_writer.setHostData(data, len);
#else
        return true;
#endif
    }

    void FRuntimeHostService::setPort(int port)
    {
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            this->m_boundPort = port;
        }
#ifndef __EMSCRIPTEN__
        this->m_writer.setPort(static_cast<int32_t>(port));
#endif
    }

    bool FRuntimeHostService::sync()
    {
#ifndef __EMSCRIPTEN__
        return this->m_writer.sync();
#else
        return true;
#endif
    }

    std::string FRuntimeHostService::buildSelfHostInfoJson(uint32_t fallbackPort) const
    {
        rapidlink::HostRecord rec;
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            rec.hostPort = this->m_boundPort > 0 ? this->m_boundPort : static_cast<int32_t>(fallbackPort);
            rec.hostType = this->m_hostType;
            rec.domain = this->m_domain;
            rec.hostData = this->m_hostData;
        }
        rec.processId = FSystem::GetCurrentProcessId();
        rec.envelopeProtoVersion = runtime_envelope_version();

        const std::string itemJson = rapidlink::detail::serializeHostRecordJson(rec);
        std::string out;
        out.reserve(128U + itemJson.size() * 2U);
        out += "{\"magic\":\"RAPIDLINK_V1\",\"domain\":";
        rapidlink::detail::appendJsonEscaped(out, rec.domain.data(), rec.domain.size());
        out += ",\"host\":";
        out += itemJson;
        out += ",\"hosts\":[";
        out += itemJson;
        out += "]}";
        return out;
    }

    void FRuntimeHostService::handleHttpMsg(const FHttpRequest &req, FHttpResponse &resp) const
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
                resp.body = this->buildSelfHostInfoJson(req.port);
            }
            else
            {
                std::string queryDomain;
                if (extractQueryParam(req.uri, "domain", queryDomain))
                {
                    resp.body = readHostsJson(rapidlink::normalizeDomain(queryDomain));
                }
                else
                {
                    resp.body = this->readHostsJson();
                }
            }
            return;
        }

        resp.statusCode = 405U;
        resp.statusText = "Method Not Allowed";
        resp.contentType = "text/plain; charset=utf-8";
        resp.body = "Method Not Allowed";
    }

    std::vector<rapidlink::HostRecord> FRuntimeHostService::listHosts() const
    {
        return listHosts(this->domain());
    }

    std::string FRuntimeHostService::readHostsJson() const
    {
        return readHostsJson(this->domain());
    }

    std::vector<rapidlink::HostRecord> FRuntimeHostService::listHosts(const std::string &domain)
    {
#ifndef __EMSCRIPTEN__
        return rapidlink::listLiveHosts(domain);
#else
        (void)domain;
        return std::vector<rapidlink::HostRecord>();
#endif
    }

    std::string FRuntimeHostService::readHostsJson(const std::string &domain)
    {
#ifndef __EMSCRIPTEN__
        return rapidlink::readLiveHostsJson(domain);
#else
        (void)domain;
        return "{\"magic\":\"RAPIDLINK_V1\",\"domain\":\"default\",\"hosts\":[]}";
#endif
    }

    void FRuntimeHostService::notifyWasmHostMetaLocked() const
    {
#ifdef __EMSCRIPTEN__
        const char *typePtr = this->m_hostType.c_str();
        const char *domainPtr = this->m_domain.c_str();
        const uint8_t *dataPtr = this->m_hostData.empty() ? NULL : this->m_hostData.data();
        const uint32_t dataLen = static_cast<uint32_t>(this->m_hostData.size());
        EM_ASM({
            if (typeof globalThis.__rapidlinkOnHostMeta === "function") {
                const t = UTF8ToString($0);
                const d = UTF8ToString($1);
                const len = $3 >>> 0;
                const bytes = len > 0 ? new Uint8Array(HEAPU8.subarray($2, $2 + len)) : new Uint8Array(0);
                globalThis.__rapidlinkOnHostMeta(t, d, bytes);
            }
        }, typePtr, domainPtr, dataPtr, dataLen);
#endif
    }
} // namespace runtime
