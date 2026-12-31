#include "wasm-host-connect-service.h"

#ifdef __EMSCRIPTEN__

#include "application/application.h"
#include "connect-manager/shared-memory/wasm-shared-memory-server.h"
#include "event-manager/event-manager.h"
#include "runtime-sdk.h"
#include <algorithm>
#include <utility>

namespace rapidlink
{

    FWasmHostConnectionService::FWasmHostConnectionService() = default;

    FWasmHostConnectionService::~FWasmHostConnectionService()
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

    void FWasmHostConnectionService::onInit()
    {
        const int boundPort = this->port();
        if (boundPort > 0)
        {
            pApplication->eventManager()->_emit(EEventType::kConnect_Listening, boundPort);
        }
    }

    void FWasmHostConnectionService::onWasmSlotRecv(void *userData, const uint8_t *data, uint32_t len)
    {
        FWasmSlot *slot = static_cast<FWasmSlot *>(userData);
        slot->service->handleBinaryMessage(slot->clientId, data, len);
    }

    bool FWasmHostConnectionService::reconcileWasmSlots()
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

            // 客户端在宿主首次轮询前撤销握手，尚未创建 transport，也要回收槽位。
            if (!slot && state == FWasmSabHub::kSlotStateClosing)
            {
                FWasmSabHub::resetSlotToFree(slotIdx);
                hasActivity = true;
                continue;
            }

            if (slot != nullptr && (state == FWasmSabHub::kSlotStateClosing || state == FWasmSabHub::kSlotStateFree ||
                                    slotCid != slot->clientId))
            {
                std::shared_ptr<FWasmSlot> dead = std::move(slot);
                if (dead->transport)
                {
                    dead->transport->cancelSends();
                    dead->transport->close();
                }
                this->handleDisconnected(dead->clientId);
                hasActivity = true;
            }

            if (this->m_wasmSlots[slotIdx] == nullptr && state == FWasmSabHub::kSlotStateConnecting && slotCid != 0U &&
                FWasmSabHub::tryOpenSlot(slotIdx, slotCid))
            {
                auto next = std::make_shared<FWasmSlot>();
                next->service = this;
                next->clientId = slotCid;
                std::unique_ptr<FSharedMemoryServer> server(new FWasmSharedMemoryServer(slotIdx));
                next->transport.reset(new FSharedMemoryTransport(std::move(server)));
                if (next->transport->listen(slotCid, localVersion))
                {
                    next->transport->setRecvCallback(&FWasmHostConnectionService::onWasmSlotRecv, next.get());
                    this->m_wasmSlots[slotIdx] = std::move(next);
                    this->handleConnected(slotCid);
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

    int FWasmHostConnectionService::port()
    {
        return FWasmSabHub::virtualPort();
    }

    bool FWasmHostConnectionService::poll()
    {
        bool hasActivity = this->reconcileWasmSlots();
        for (size_t i = 0U; i < this->m_wasmSlots.size(); ++i)
        {
            std::shared_ptr<FWasmSlot> slot = this->m_wasmSlots[i];
            if (slot && slot->transport)
            {
                hasActivity |= slot->transport->poll();
                // 回调内可能已释放或复用当前槽位，只清理本轮持有的会话。
                if (!slot->transport->isOpen() && this->m_wasmSlots[i] == slot)
                {
                    this->closeClient(slot->clientId);
                    hasActivity = true;
                }
            }
        }
        return hasActivity;
    }

    bool FWasmHostConnectionService::sendBinaryParts(uint32_t clientId, const uint8_t *head, uint32_t headLen,
                                                     const uint8_t *body, uint32_t bodyLen)
    {
        if (head == nullptr || headLen == 0U || (bodyLen > 0U && body == nullptr))
        {
            return false;
        }
        for (size_t i = 0U; i < this->m_wasmSlots.size(); ++i)
        {
            std::shared_ptr<FWasmSlot> slot = this->m_wasmSlots[i];
            if (slot && slot->clientId == clientId && slot->transport)
            {
                return slot->transport->sendParts(head, headLen, body, bodyLen);
            }
        }
        return false;
    }

    void FWasmHostConnectionService::closeFastChannel(uint32_t clientId)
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

    void FWasmHostConnectionService::closeClient(uint32_t clientId)
    {
        this->closeFastChannel(clientId);
        this->handleDisconnected(clientId);
    }

    bool FWasmHostConnectionService::waitForRequest()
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

    bool FWasmHostConnectionService::supportsSyncWait() const
    {
        return FWasmSabHub::supportsSyncWait();
    }
} // namespace rapidlink

#endif
