#ifndef FWASM_HOST_CONNECT_SERVICE_H
#define FWASM_HOST_CONNECT_SERVICE_H

#ifdef __EMSCRIPTEN__

#include "connect-manager/shared-memory/shared-memory-transport.h"
#include "host-connect-service.h"
#include <cstdint>
#include <memory>
#include <vector>

namespace runtime
{

	/** Emscripten 单线程 WASM 宿主连接服务（直接继承 FHostConnectService，基于 SharedArrayBuffer 多槽协调） */
	class FWasmHostConnectService : public FHostConnectService
	{
	public:
		FWasmHostConnectService();
		~FWasmHostConnectService() override;

		FWasmHostConnectService(const FWasmHostConnectService &) = delete;
		FWasmHostConnectService &operator=(const FWasmHostConnectService &) = delete;

		void onInit() override;
		int port() override;

		bool poll() override;
		bool sendBinaryParts(unsigned int client, const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen) override;
		void closeFastChannel(unsigned int clientId) override;

		bool waitForRequest() override;
		bool supportsSyncWait() const override;

	protected:
		void closeClient(uint32_t clientId) override;

	private:
		struct FWasmSlot
		{
			FWasmHostConnectService *service = NULL;
			uint32_t clientId = 0U;
			std::unique_ptr<FSharedMemoryTransport> transport;
		};

		bool reconcileWasmSlots();
		static void onWasmSlotRecv(void *userData, const uint8_t *data, uint32_t len);

	private:
		std::vector<std::shared_ptr<FWasmSlot>> m_wasmSlots;
	};
} // namespace runtime

#endif

#endif
