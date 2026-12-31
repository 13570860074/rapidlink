#ifndef FHOST_MANAGER_H
#define FHOST_MANAGER_H

#include "protocol/host-info.h"
#include <memory>
#include <mutex>

namespace rapidlink
{
    struct FHttpRequest;
    struct FHttpResponse;
    class HostRegistryWriter;

    /** 维护宿主信息，监听端口就绪后发布注册记录并响应宿主发现请求。 */
    class FHostManager
    {
      public:
        FHostManager();
        ~FHostManager();

        FHostManager(const FHostManager &) = delete;
        FHostManager &operator=(const FHostManager &) = delete;

        void onInit();

        /** 在同一把锁下读取宿主身份和元数据。 */
        HostRecord hostInfo() const;
        void setHostType(const char *hostType);
        bool setMetadata(const uint8_t *metadata, uint32_t metadataSize);

        /** 按端口列出存活的宿主，必要时补写自身的注册记录。 */
        std::vector<HostRecord> listHosts();

      private:
        static void onListeningEvent(void *userData, int boundPort);
        static void onHttpMsgEvent(void *userData, const FHttpRequest *req, FHttpResponse *resp);
        void handleHttpMsg(const FHttpRequest &req, FHttpResponse &resp);
        void publishLocked();
#ifndef __EMSCRIPTEN__
        static void retryRegistration(void *userData);
#endif

        mutable std::mutex m_mutex;
        HostRecord m_self;
        int m_listeningEventId = -1;
        int m_httpMsgEventId = -1;
#ifndef __EMSCRIPTEN__
        std::unique_ptr<HostRegistryWriter> m_writer;
        bool m_registered = false;
        uint32_t m_retryTimer = 0U;
        unsigned m_retryCount = 0U;
#endif
    };
} // namespace rapidlink

#endif
