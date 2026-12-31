#ifndef FNATIVE_HOST_CONNECT_SERVICE_H
#define FNATIVE_HOST_CONNECT_SERVICE_H

#include "host-connect-service.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

namespace rapidlink
{

    class FHostFastChannel;
    class FWebSocketServer;

    /** 原生平台宿主连接服务（直接继承 FHostConnectionService，承载同端口 WebSocket/HTTP 与共享内存加速通道） */
    class FNativeHostConnectionService : public FHostConnectionService
    {
      public:
        FNativeHostConnectionService();
        ~FNativeHostConnectionService() override;

        FNativeHostConnectionService(const FNativeHostConnectionService &) = delete;
        FNativeHostConnectionService &operator=(const FNativeHostConnectionService &) = delete;

        void onInit() override;
        int port() override;

        bool poll() override;
        void beginSyncWait() override;
        bool setSyncSleeping(bool sleeping) override;
        void endSyncWait() override;

        bool sendBinaryParts(uint32_t clientId, const uint8_t *head, uint32_t headLen, const uint8_t *body,
                             uint32_t bodyLen) override;

        bool createFastChannel(uint32_t clientId, uint32_t envelopeVersion, std::string &channelName) override;
        bool isFastChannel(uint32_t clientId) override;
        bool activateFastChannel(uint32_t clientId) override;
        void closeFastChannel(uint32_t clientId) override;

        bool supportsSyncWait() const override;

      protected:
        void closeClient(uint32_t clientId) override;

      private:
        void runServerLoop();

      private:
        std::thread m_thread;
        std::atomic_bool m_stopRequested;
        std::condition_variable m_readyCv;
        bool m_startupComplete;
        /** 由工作线程持有，访问时必须持有 m_mutex。 */
        FWebSocketServer *m_webSocketServer;
        std::unique_ptr<FHostFastChannel> m_fastChannel;
    };
} // namespace rapidlink

#endif
