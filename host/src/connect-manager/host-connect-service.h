#ifndef FHostConnectService_H
#define FHostConnectService_H

#include "connect-manager/http-message.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#ifdef __EMSCRIPTEN__
#include "shared-memory/shared-memory-transport.h"
#else
#include <thread>
#endif

namespace runtime
{

#ifndef __EMSCRIPTEN__
	class FHostFastChannel;
	class FWebSocketServer;
#endif

	class FHostConnectService
	{
	public:
		FHostConnectService();
		~FHostConnectService();

		FHostConnectService(const FHostConnectService &) = delete;
		FHostConnectService &operator=(const FHostConnectService &) = delete;

		void onInit();
		int port();

		bool poll();
		void beginSyncWait();
		void endSyncWait();

		bool sendBinaryMsg(unsigned int client, const uint8_t *data, uint32_t len);
		bool sendBinaryParts(unsigned int client, const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen);

		bool createFastChannel(unsigned int clientId, uint32_t envelopeVersion, std::string &channelName);
		bool activateFastChannel(unsigned int clientId);
		void closeFastChannel(unsigned int clientId);

#ifdef __EMSCRIPTEN__
		bool waitForRequest();
		bool supportsSyncWait() const;
#endif

	private:
#ifdef __EMSCRIPTEN__
		struct FWasmSlot
		{
			FHostConnectService *service = NULL;
			uint32_t clientId = 0U;
			std::unique_ptr<FSharedMemoryTransport> transport;
		};

		bool reconcileWasmSlots();
		static void onWasmSlotRecv(void *userData, const uint8_t *data, uint32_t len);
#else
		static void onCreateThread(FHostConnectService *pointer);
#endif

		void handleConnection(uint32_t clientId);
		void handleDisconnected(uint32_t clientId);
		void handleRecvBinaryMsg(uint32_t clientId, const uint8_t *data, uint32_t len);
		void handleHttpMsg(const FHttpRequest &req, FHttpResponse &resp);

	private:
		mutable std::mutex m_mutex;

#ifdef __EMSCRIPTEN__
		std::vector<std::shared_ptr<FWasmSlot>> m_wasmSlots;
#else
		std::thread m_thread;
		std::atomic_bool m_bStopThread;
		std::condition_variable m_readyCv;
		bool m_startupComplete;
		FWebSocketServer *m_webSocketServer;
		FHostFastChannel *m_fastChannel;
#endif

		std::vector<uint32_t> m_clientIds;
	};
} // namespace runtime

#endif
