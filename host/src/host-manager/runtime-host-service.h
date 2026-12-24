#ifndef FRUNTIME_HOST_SERVICE_H
#define FRUNTIME_HOST_SERVICE_H

#include "FHostRegistry.h"
#include "connect-manager/http-message.h"
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace runtime
{
    /**
     * 宿主元数据注册与跨进程/跨端发现服务：
     * 1. 维护当前宿主 hostType、domain、hostData 及本地文件锁宿主表（FHostRegistry.h）；
     * 2. 订阅连接层 kConnect_Listening 与 kConnect_HttpMsg 事件；
     * 3. 仅拦截 /.rapidlink/v1/hosts 与 /.rapidlink/v1/info 宿主发现路由（附带浏览器 PNA 跨域头），
     *    其余 HTTP 路由保持未处理状态交由其他业务服务响应。
     */
    class FRuntimeHostService
    {
    public:
        FRuntimeHostService(
            const std::string &initialHostType = std::string(),
            const std::string &initialDomain = std::string("default"),
            const std::vector<uint8_t> &initialHostData = std::vector<uint8_t>());
        ~FRuntimeHostService();

        FRuntimeHostService(const FRuntimeHostService &) = delete;
        FRuntimeHostService &operator=(const FRuntimeHostService &) = delete;

        void onInit();
        void close();

        std::string hostType() const;
        void setHostType(const char *hostType);

        std::string domain() const;
        void setDomain(const char *domain);

        std::vector<uint8_t> hostData() const;
        bool setHostData(const uint8_t *data, uint32_t len);

        void setPort(int port);
        bool sync();

        void handleHttpMsg(const FHttpRequest &req, FHttpResponse &resp) const;

        std::vector<rapidlink::HostRecord> listHosts() const;
        std::string readHostsJson() const;

        static std::vector<rapidlink::HostRecord> listHosts(const std::string &domain);
        static std::string readHostsJson(const std::string &domain);

    private:
        static void onListeningEvent(void *userData, int boundPort);
        static void onHttpMsgEvent(void *userData, const FHttpRequest *req, FHttpResponse *resp);

        std::string buildSelfHostInfoJson(uint32_t fallbackPort) const;
        void notifyWasmHostMetaLocked() const;

    private:
        mutable std::mutex m_mutex;
        std::string m_hostType;
        std::string m_domain;
        std::vector<uint8_t> m_hostData;
        int m_boundPort;
        int m_listeningEventId;
        int m_httpMsgEventId;
#ifndef __EMSCRIPTEN__
        rapidlink::HostRegistryWriter m_writer;
#endif
    };
} // namespace runtime

#endif
