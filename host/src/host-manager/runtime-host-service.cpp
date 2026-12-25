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

    FRuntimeHostService::FRuntimeHostService()
        : m_boundPort(0),
          m_listeningEventId(-1),
          m_httpMsgEventId(-1)
    {
#ifndef __EMSCRIPTEN__
        this->m_writer.setEnvelopeVersion(runtime_envelope_version());
#endif
    }

    FRuntimeHostService::~FRuntimeHostService()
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
        this->close();
    }

    void FRuntimeHostService::onInit()
    {
        this->m_listeningEventId = pApplication->eventManager()->on(
            EEventType::kConnect_Listening,
            reinterpret_cast<void *>(&FRuntimeHostService::onListeningEvent),
            this);
        this->m_httpMsgEventId = pApplication->eventManager()->on(
            EEventType::kConnect_HttpMsg,
            reinterpret_cast<void *>(&FRuntimeHostService::onHttpMsgEvent),
            this);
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
        static_cast<FRuntimeHostService *>(userData)->setPort(boundPort);
    }

    void FRuntimeHostService::onHttpMsgEvent(void *userData, const FHttpRequest *req, FHttpResponse *resp)
    {
        if (!resp->handled)
        {
            static_cast<FRuntimeHostService *>(userData)->handleHttpMsg(*req, *resp);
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
            rec.hostData = this->m_hostData;
        }
        rec.processId = FSystem::GetCurrentProcessId();
        rec.envelopeProtoVersion = runtime_envelope_version();

        const std::string itemJson = rapidlink::detail::serializeHostRecordJson(rec);
        std::string out;
        out.reserve(64U + itemJson.size() * 2U);
        out += "{\"magic\":\"RAPIDLINK_V1\",\"host\":";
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
                resp.body = readHostsJson();
            }
            return;
        }

        resp.statusCode = 405U;
        resp.statusText = "Method Not Allowed";
        resp.contentType = "text/plain; charset=utf-8";
        resp.body = "Method Not Allowed";
    }

    std::vector<rapidlink::HostRecord> FRuntimeHostService::listHosts()
    {
#ifndef __EMSCRIPTEN__
        return rapidlink::listLiveHosts();
#else
        return std::vector<rapidlink::HostRecord>();
#endif
    }

    std::string FRuntimeHostService::readHostsJson()
    {
#ifndef __EMSCRIPTEN__
        return rapidlink::readLiveHostsJson();
#else
        return "{\"magic\":\"RAPIDLINK_V1\",\"hosts\":[]}";
#endif
    }

    void FRuntimeHostService::notifyWasmHostMetaLocked() const
    {
#ifdef __EMSCRIPTEN__
        const char *typePtr = this->m_hostType.c_str();
        const uint8_t *dataPtr = this->m_hostData.empty() ? NULL : this->m_hostData.data();
        const uint32_t dataLen = static_cast<uint32_t>(this->m_hostData.size());
        EM_ASM({
            if (typeof globalThis.__rapidlinkOnHostMeta === "function") {
                const t = UTF8ToString($0);
                const len = $2 >>> 0;
                const bytes = len > 0 ? new Uint8Array(HEAPU8.subarray($1, $1 + len)) : new Uint8Array(0);
                globalThis.__rapidlinkOnHostMeta(t, bytes);
            }
        }, typePtr, dataPtr, dataLen);
#endif
    }
} // namespace runtime
