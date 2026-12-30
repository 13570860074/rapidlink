#include "script-manager.h"
#include "application/application.h"
#include "connect-manager/connect-manager.h"
#include "host-manager/host-manager.h"
#include "task-manager/task-manager.h"
#include "protocol/core/close-fast-channel-task.h"
#include "protocol/core/create-fast-channel-reply.h"
#include "protocol/core/create-fast-channel-task.h"
#include "protocol/core/query-host-info-reply.h"
#include "protocol/core/query-host-info-task.h"
#include <string>

namespace rapidlink
{

    void FScriptManager::onInit()
    {
    }

    bool FScriptManager::onRequest(uint32_t clientId, envelope_t *envelope)
    {
        if (envelope == NULL)
        {
            return false;
        }
        switch (envelope->flag)
        {
        case FQueryHostInfoTask::kFlag:
            this->handleQueryHostInfo(clientId, *envelope);
            return true;
        case FCreateFastChannelTask::kFlag:
            this->handleCreateFastChannel(clientId, *envelope);
            return true;
        case FCloseFastChannelTask::kFlag:
            this->handleCloseFastChannel(clientId, *envelope);
            return true;
        default:
            return false;
        }
    }

    void FScriptManager::handleQueryHostInfo(uint32_t clientId, const envelope_t &envelope)
    {
        FQueryHostInfoTask task;
        if (envelope.type != ENVELOPE_MESSAGE_REQUEST ||
            !task.parse(envelope.payload, envelope.payloadLen))
        {
            return;
        }

        FQueryHostInfoReply reply;
        reply.host = pApplication->hostManager()->hostInfo();
        this->sendReply(clientId, envelope, reply);
    }

    void FScriptManager::handleCreateFastChannel(uint32_t clientId, const envelope_t &envelope)
    {
        FCreateFastChannelTask task;
        if (envelope.type != ENVELOPE_MESSAGE_REQUEST ||
            !task.parse(envelope.payload, envelope.payloadLen))
        {
            return;
        }

        FConnectManager *connections = pApplication->connectManager();
        std::string channelName;
        const bool created = connections->createFastChannel(clientId, envelope.version, channelName);

        FCreateFastChannelReply reply;
        reply.stateCode = created ? 0 : -1;
        if (created)
        {
            reply.channelName = channelName;
        }

        const bool replied = this->sendReply(clientId, envelope, reply);
        bool activated = false;
        if (replied && created)
        {
            activated = connections->activateFastChannel(clientId);
        }
        if (created && !activated)
        {
            connections->closeFastChannel(clientId);
        }
    }

    void FScriptManager::handleCloseFastChannel(uint32_t clientId, const envelope_t &envelope)
    {
        FCloseFastChannelTask task;
        if (envelope.type != ENVELOPE_MESSAGE_REQUEST ||
            !task.parse(envelope.payload, envelope.payloadLen))
        {
            return;
        }
        pApplication->connectManager()->closeFastChannel(clientId);
    }

    bool FScriptManager::sendReply(uint32_t clientId, const envelope_t &request, const FReply &reply)
    {
        if (request.id == 0ULL)
        {
            return false;
        }
        const std::string payload = reply.stringify();
        envelope_t frame = {};
        frame.type = ENVELOPE_MESSAGE_RESPONSE;
        frame.id = request.id;
        frame.seq = request.seq;
        frame.flag = request.flag;
        frame.payload = payload.empty() ? NULL : reinterpret_cast<const uint8_t *>(payload.data());
        frame.payloadLen = static_cast<uint32_t>(payload.size());
        return pApplication->taskManager()->send(clientId, frame);
    }

} // namespace rapidlink
