#include "wasm-host-connect-service.h"

#ifdef __EMSCRIPTEN__

#include "application/application.h"
#include "connect-manager/shared-memory/wasm-shared-memory-server.h"
#include "event-manager/event-manager.h"
#include "runtime-sdk.h"
#include <algorithm>
#include <utility>

namespace runtime
{

	FWasmHostConnectService::FWasmHostConnectService() = default;

	FWasmHostConnectService::~FWasmHostConnectService()
	{
		auto slots = std::move(this->m_wasmSlots);
		this->m_wasmSlots.clear();
		for (auto &slot : slots)
		{
			if (slot && slot->transport)
			{
				slot->transport->cancelSends();
				slot->transport->close();
			}
		}
	}

	void FWasmHostConnectService::onInit()
	{
		const int boundPort = this->port();
		if (boundPort > 0)
		{
			pApplication->eventManager()->_emit(EEventType::kConnect_Listening, boundPort);
		}
	}

	void FWasmHostConnectService::onWasmSlotRecv(void *userData, const uint8_t *data, uint32_t len)
	{
		FWasmSlot *slot = static_cast<FWasmSlot *>(userData);
		slot->service->handleRecvBinaryMsg(slot->clientId, data, len);
	}

	bool FWasmHostConnectService::reconcileWasmSlots()
	{
		if (!FWasmSabHub::ensureAttached())
		{
			return false;
		}
		const uint32_t maxClients = FWasmSabHub::maxClients();
		if (this->m_wasmSlots.size() != maxClients)
		{
			this->m_wasmSlots.resize(maxClients);
		}

		bool hasActivity = false;
		const uint32_t localVersion = runtime_envelope_version();
		for (uint32_t slotIdx = 0U; slotIdx < maxClients; ++slotIdx)
		{
			const uint32_t state = FWasmSabHub::slotState(slotIdx);
			const uint32_t slotCid = FWasmSabHub::slotClientId(slotIdx);
			std::shared_ptr<FWasmSlot> &slot = this->m_wasmSlots[slotIdx];

			if (slot != nullptr &&
				(state == FWasmSabHub::kSlotStateClosing ||
				 state == FWasmSabHub::kSlotStateFree ||
				 slotCid != slot->clientId))
			{
				std::shared_ptr<FWasmSlot> dead = std::move(slot);
				if (dead->transport)
				{
					dead->transport->cancelSends();
					dead->transport->close();
				}
				if (FWasmSabHub::slotState(slotIdx) == FWasmSabHub::kSlotStateClosing)
				{
					FWasmSabHub::resetSlotToFree(slotIdx);
				}
				this->handleDisconnected(dead->clientId);
				hasActivity = true;
			}

			if (this->m_wasmSlots[slotIdx] == nullptr &&
				state == FWasmSabHub::kSlotStateConnecting &&
				slotCid != 0U)
			{
				FWasmSabHub::setSlotState(slotIdx, FWasmSabHub::kSlotStateOpen);
				std::shared_ptr<FWasmSlot> next(new FWasmSlot());
				next->service = this;
				next->clientId = slotCid;
				std::unique_ptr<FSharedMemoryServer> server(new FWasmSharedMemoryServer(slotIdx));
				next->transport.reset(new FSharedMemoryTransport(std::move(server)));
				if (next->transport->listen(slotCid, localVersion))
				{
					next->transport->setRecvCallback(&FWasmHostConnectService::onWasmSlotRecv, next.get());
					this->m_wasmSlots[slotIdx] = std::move(next);
					this->handleConnection(slotCid);
					hasActivity = true;
				}
				else
				{
					FWasmSabHub::resetSlotToFree(slotIdx);
				}
			}
		}
		return hasActivity;
	}

	int FWasmHostConnectService::port()
	{
		return FWasmSabHub::virtualPort();
	}

	bool FWasmHostConnectService::poll()
	{
		bool hasActivity = this->reconcileWasmSlots();
		for (size_t i = 0U; i < this->m_wasmSlots.size(); ++i)
		{
			std::shared_ptr<FWasmSlot> slot = this->m_wasmSlots[i];
			if (slot && slot->transport && slot->transport->poll())
			{
				hasActivity = true;
			}
		}
		return hasActivity;
	}

	bool FWasmHostConnectService::sendBinaryParts(unsigned int client, const uint8_t *head, uint32_t headLen, const uint8_t *body, uint32_t bodyLen)
	{
		if (head == nullptr || headLen == 0U || (bodyLen > 0U && body == nullptr))
		{
			return false;
		}
		for (size_t i = 0U; i < this->m_wasmSlots.size(); ++i)
		{
			std::shared_ptr<FWasmSlot> slot = this->m_wasmSlots[i];
			if (slot && slot->clientId == client && slot->transport)
			{
				return slot->transport->sendParts(head, headLen, body, bodyLen);
			}
		}
		return false;
	}

	void FWasmHostConnectService::closeFastChannel(unsigned int clientId)
	{
		for (size_t i = 0U; i < this->m_wasmSlots.size(); ++i)
		{
			if (this->m_wasmSlots[i] && this->m_wasmSlots[i]->clientId == clientId)
			{
				std::shared_ptr<FWasmSlot> dead = std::move(this->m_wasmSlots[i]);
				if (dead->transport)
				{
					dead->transport->cancelSends();
					dead->transport->close();
				}
				break;
			}
		}
	}

	void FWasmHostConnectService::closeClient(uint32_t clientId)
	{
		this->closeFastChannel(clientId);
		this->handleDisconnected(clientId);
	}

	bool FWasmHostConnectService::waitForRequest()
	{
		uint32_t pendingMask = 0U;
		const size_t count = std::min<size_t>(this->m_wasmSlots.size(), FWasmSabHub::kMaxSupportedClients);
		for (size_t i = 0U; i < count; ++i)
		{
			const auto &slot = this->m_wasmSlots[i];
			if (slot && slot->transport && slot->transport->hasPendingOutbound())
			{
				pendingMask |= (1U << static_cast<uint32_t>(i));
			}
		}
		return FWasmSabHub::waitForWake(pendingMask);
	}

	bool FWasmHostConnectService::supportsSyncWait() const
	{
		return FWasmSabHub::supportsSyncWait();
	}
} // namespace runtime

#endif
