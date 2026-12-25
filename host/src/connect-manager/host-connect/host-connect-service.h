#ifndef FHOST_CONNECT_SERVICE_H
#define FHOST_CONNECT_SERVICE_H

#include "connect-manager/http-message.h"
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace runtime
{

	/** 宿主连接服务抽象基类（统一封装客户端握手校验、连接表维护与内部事件派发） */
	class FHostConnectService
	{
	public:
		FHostConnectService();
		virtual ~FHostConnectService();

		FHostConnectService(const FHostConnectService &) = delete;
		FHostConnectService &operator=(const FHostConnectService &) = delete;

		virtual void onInit() = 0;
		virtual int port() = 0;

		virtual bool poll() = 0;
		virtual void beginSyncWait();
		virtual void endSyncWait();

		virtual bool sendBinaryMsg(unsigned int client, const uint8_t *data, uint32_t len);
		virtual bool sendBinaryParts(unsigned int client, const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen) = 0;

		virtual bool createFastChannel(unsigned int clientId, uint32_t envelopeVersion, std::string &channelName);
		virtual bool activateFastChannel(unsigned int clientId);
		virtual void closeFastChannel(unsigned int clientId) = 0;

		virtual bool waitForRequest();
		virtual bool supportsSyncWait() const = 0;

	protected:
		virtual void closeClient(uint32_t clientId) = 0;

		void handleConnection(uint32_t clientId);
		void handleDisconnected(uint32_t clientId);
		void handleRecvBinaryMsg(uint32_t clientId, const uint8_t *data, uint32_t len);
		void handleHttpMsg(const FHttpRequest &req, FHttpResponse &resp);

	private:
		bool sendInitHost(uint32_t clientId, uint32_t envelopeVersion);

	protected:
		mutable std::mutex m_mutex;
		std::vector<uint32_t> m_clientIds;
	};
} // namespace runtime

#endif
