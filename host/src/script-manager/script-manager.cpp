#include "script-manager.h"
#include "FSystem.h"
#include "application/application.h"
#include "runtime-sdk.h"
#include "task-manager/core/close-fast-channel-task.h"
#include "task-manager/core/create-fast-channel-reply.h"
#include "task-manager/core/create-fast-channel-task.h"
#include "task-manager/core/query-host-info-reply.h"
#include "task-manager/core/query-host-info-task.h"
#include <string>

namespace runtime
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
        !task.parse(envelope.payload, envelope.payloadLen, true))
    {
        return;
    }

    FQueryHostInfoReply reply;
    reply.hostPort = pApplication->connectManager()->hostConnectService()->port();
    reply.processId = FSystem::GetCurrentProcessId();
    reply.envelopeProtoVersion = runtime_envelope_version();
    reply.hostType = pApplication->hostManager()->hostType();
    reply.hostData = pApplication->hostManager()->hostData();
    if (reply.hostData.size() > FTask::kMaxHostDataBytes)
    {
        return;
    }

    this->sendReply(clientId, envelope.id, reply);
}

void FScriptManager::handleCreateFastChannel(uint32_t clientId, const envelope_t &envelope)
{
    FCreateFastChannelTask task;
    if (envelope.type != ENVELOPE_MESSAGE_REQUEST ||
        !task.parse(envelope.payload, envelope.payloadLen, true))
    {
        return;
    }

    FHostConnectService *connectService = pApplication->connectManager()->hostConnectService();
    std::string channelName;
    const bool created = connectService->createFastChannel(clientId, envelope.version, channelName);

    FCreateFastChannelReply reply;
    reply.stateCode = created ? 0 : -1;
    if (created)
    {
        reply.channelName = channelName;
    }

    const bool replied = this->sendReply(clientId, envelope.id, reply);
    bool activated = false;
    if (replied && created)
    {
        activated = connectService->activateFastChannel(clientId);
    }
    if (created && !activated)
    {
        connectService->closeFastChannel(clientId);
    }
}

void FScriptManager::handleCloseFastChannel(uint32_t clientId, const envelope_t &envelope)
{
    FCloseFastChannelTask task;
    if (envelope.type != ENVELOPE_MESSAGE_REQUEST ||
        !task.parse(envelope.payload, envelope.payloadLen, true))
    {
        return;
    }
    pApplication->connectManager()->hostConnectService()->closeFastChannel(clientId);
}

bool FScriptManager::sendReply(uint32_t clientId, uint64_t taskId, const FReply &reply)
{
    if (taskId == 0ULL)
    {
        return false;
    }
    const std::string payload = reply.stringify();
    envelope_t frame = {};
    frame.type = ENVELOPE_MESSAGE_RESPONSE;
    frame.id = taskId;
    frame.payload = payload.empty() ? NULL : reinterpret_cast<const uint8_t *>(payload.data());
    frame.payloadLen = static_cast<uint32_t>(payload.size());
    return pApplication->taskManager()->send(clientId, frame);
}

} // namespace runtime
