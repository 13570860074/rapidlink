#include "host-connect-service.h"
#include "application/application.h"
#include "task/connection-record.h"
#include "event-manager/event-manager.h"
#include "host-manager/host-manager.h"
#include "protocol/core/init-client-task.h"
#include "protocol/core/init-host-task.h"
#include "runtime-sdk.h"
#include "envelope.h"
#include <algorithm>

namespace rapidlink
{

    FHostConnectionService::FHostConnectionService() = default;

    FHostConnectionService::~FHostConnectionService() = default;

    void FHostConnectionService::beginSyncWait() {}

    void FHostConnectionService::endSyncWait() {}

    bool FHostConnectionService::createFastChannel(uint32_t clientId, uint32_t envelopeVersion,
                                                   std::string &channelName)
    {
        (void)clientId;
        (void)envelopeVersion;
        channelName.clear();
        return false;
    }

    bool FHostConnectionService::activateFastChannel(uint32_t clientId)
    {
        (void)clientId;
        return false;
    }

    bool FHostConnectionService::waitForRequest()
    {
        return false;
    }

    bool FHostConnectionService::hasClient(uint32_t clientId) const
    {
        std::lock_guard<std::mutex> lock(this->m_mutex);
        return std::find(this->m_clientIds.begin(), this->m_clientIds.end(), clientId) != this->m_clientIds.end();
    }

    bool FHostConnectionService::disconnectClient(uint32_t clientId)
    {
        if (clientId == 0U || !this->hasClient(clientId))
        {
            return false;
        }
        this->closeClient(clientId);
        this->handleDisconnected(clientId);
        return true;
    }

    void FHostConnectionService::handleHttpMsg(const FHttpRequest &req, FHttpResponse &resp)
    {
        pApplication->eventManager()->_emit(EEventType::kConnect_HttpMsg, &req, &resp);
    }

    bool FHostConnectionService::sendInitHost(uint32_t clientId, uint32_t version)
    {
        FInitHostTask task;
        task.host = pApplication->hostManager()->hostInfo();
        task.host.envelopeProtoVersion = version;
        task.clientId = clientId;

        const std::string payload = task.stringify();
        envelope_t envelope = {};
        envelope.version = version;
        envelope.type = ENVELOPE_MESSAGE_REQUEST;
        envelope.flag = FInitHostTask::kFlag;
        envelope.payloadLen = static_cast<uint32_t>(payload.size());
        envelope.payload = payload.empty() ? NULL : reinterpret_cast<const uint8_t *>(payload.data());

        uint8_t header[ENVELOPE_HEADER_SIZE_VERSION1];
        const uint32_t headerSize = envelope_encode_header(&envelope, header, sizeof(header));
        return headerSize != 0U &&
               this->sendBinaryParts(clientId, header, headerSize, envelope.payload, envelope.payloadLen);
    }

    void FHostConnectionService::handleConnected(uint32_t clientId)
    {
        this->sendInitHost(clientId, runtime_envelope_version());
    }

    void FHostConnectionService::handleDisconnected(uint32_t clientId)
    {
        if (clientId == 0U)
        {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            const auto it = std::find(this->m_clientIds.begin(), this->m_clientIds.end(), clientId);
            if (it == this->m_clientIds.end())
            {
                return;
            }
            this->m_clientIds.erase(it);
        }
        this->closeFastChannel(clientId);
        pApplication->eventManager()->_emit(EEventType::kConnect_Close, clientId);
    }

    void FHostConnectionService::handleBinaryMessage(uint32_t clientId, const uint8_t *msg, uint32_t len)
    {
        if (clientId == 0U || msg == NULL)
        {
            return;
        }

        if (this->hasClient(clientId))
        {
            if (envelope_payload_flag(msg, len) == FInitClientTask::kFlag)
            {
                return;
            }
            pApplication->eventManager()->_emit(EEventType::kConnect_RecvMsg, static_cast<uint32_t>(clientId),
                                                static_cast<const uint8_t *>(msg), static_cast<uint32_t>(len));
            return;
        }

        /** 高版本首包由对端按我们的版本补发，等待期间不注册连接。 */
        const uint32_t localVersion = runtime_envelope_version();
        envelope_t envelope = {};
        if (envelope_payload_version(msg, len) > localVersion || envelope_decode(msg, len, &envelope) != ENVELOPE_TRUE)
        {
            return;
        }
        FInitClientTask initClientTask;
        /** 先验证身份，再按较低版本重发 InitHost，确保业务首包排在握手之后。 */
        if (envelope.flag != FInitClientTask::kFlag || !initClientTask.parse(envelope.payload, envelope.payloadLen) ||
            (envelope.version < localVersion && !this->sendInitHost(clientId, envelope.version)))
        {
            this->closeClient(clientId);
            return;
        }

        {
            std::lock_guard<std::mutex> lock(this->m_mutex);
            this->m_clientIds.push_back(clientId);
        }
        FClientRecord record;
        record.clientId = clientId;
        record.processId = initClientTask.processId;
        record.envelopeProtoVersion = envelope.version;
        record.syncFlag = initClientTask.syncFlag;
        record.metadata = std::move(initClientTask.metadata);
        pApplication->eventManager()->_emit(EEventType::kConnect_Open, static_cast<const FClientRecord *>(&record));
    }
} // namespace rapidlink
