#ifndef FHOST_CONNECT_SERVICE_H
#define FHOST_CONNECT_SERVICE_H

#include "connect-manager/http-websocket/http-message.h"
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace rapidlink
{

    /** 宿主连接服务抽象基类（统一封装客户端握手校验、连接表维护与内部事件派发） */
    class FHostConnectionService
    {
      public:
        FHostConnectionService();
        virtual ~FHostConnectionService();

        FHostConnectionService(const FHostConnectionService &) = delete;
        FHostConnectionService &operator=(const FHostConnectionService &) = delete;

        virtual void onInit() = 0;
        virtual int port() = 0;

        virtual bool poll() = 0;
        virtual void beginSyncWait();
        virtual bool setSyncSleeping(bool /*sleeping*/) { return false; }
        virtual void endSyncWait();

        virtual bool sendBinaryParts(uint32_t clientId, const uint8_t *head, uint32_t headLen, const uint8_t *body,
                                     uint32_t bodyLen) = 0;

        virtual bool createFastChannel(uint32_t clientId, uint32_t envelopeVersion, std::string &channelName);
        virtual bool isFastChannel(uint32_t) { return false; }
        virtual bool activateFastChannel(uint32_t clientId);
        virtual void closeFastChannel(uint32_t clientId) = 0;

        virtual bool waitForRequest();
        virtual bool supportsSyncWait() const = 0;

        /** 主动断开指定已握手客户端并触发内部清理与关闭通知（不持有 m_mutex 调用子类 closeClient） */
        bool disconnectClient(uint32_t clientId);

      protected:
        virtual void closeClient(uint32_t clientId) = 0;

        void handleConnected(uint32_t clientId);
        void handleDisconnected(uint32_t clientId);
        void handleBinaryMessage(uint32_t clientId, const uint8_t *data, uint32_t len);
        void handleHttpMsg(const FHttpRequest &req, FHttpResponse &resp);

        mutable std::mutex m_mutex;

      private:
        bool hasClient(uint32_t clientId) const;
        bool sendInitHost(uint32_t clientId, uint32_t version);

        std::vector<uint32_t> m_clientIds;
    };
} // namespace rapidlink

#endif
