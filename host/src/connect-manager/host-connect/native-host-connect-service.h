#ifndef FNATIVE_HOST_CONNECT_SERVICE_H
#define FNATIVE_HOST_CONNECT_SERVICE_H

#include "host-connect-service.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <string>
#include <thread>

namespace runtime
{

	class FHostFastChannel;
	class FWebSocketServer;

	/** 原生平台宿主连接服务（直接继承 FHostConnectService，承载同端口 WebSocket/HTTP 与共享内存加速通道） */
	class FNativeHostConnectService : public FHostConnectService
	{
	public:
		FNativeHostConnectService();
		~FNativeHostConnectService() override;

		FNativeHostConnectService(const FNativeHostConnectService &) = delete;
		FNativeHostConnectService &operator=(const FNativeHostConnectService &) = delete;

		void onInit() override;
		int port() override;

		bool poll() override;
		void beginSyncWait() override;
		void endSyncWait() override;

		bool sendBinaryParts(unsigned int client, const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen) override;

		bool createFastChannel(unsigned int clientId, uint32_t envelopeVersion, std::string &channelName) override;
		bool activateFastChannel(unsigned int clientId) override;
		void closeFastChannel(unsigned int clientId) override;

		bool supportsSyncWait() const override;

	protected:
		void closeClient(uint32_t clientId) override;

	private:
		static void onCreateThread(FNativeHostConnectService *pointer);

	private:
		std::thread m_thread;
		std::atomic_bool m_bStopThread;
		std::condition_variable m_readyCv;
		bool m_startupComplete;
		FWebSocketServer *m_webSocketServer;
		FHostFastChannel *m_fastChannel;
	};
} // namespace runtime

#endif
