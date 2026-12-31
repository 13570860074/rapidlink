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

    bool FScriptManager::onRequest(uint32_t clientId, const envelope_t *envelope)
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

    bool FScriptManager::parseRequest(uint32_t clientId, const envelope_t &request, FTask &task)
    {
        if (request.type == ENVELOPE_MESSAGE_REQUEST && task.parse(request.payload, request.payloadLen))
        {
            return true;
        }
        // 控制帧由本层消费，业务兜底逻辑不会再为它生成错误回复。
        if ((request.ctrl & ENVELOPE_CTRL_EXPECT_REPLY) != 0U)
        {
            this->sendReply(clientId, request, nullptr);
        }
        return false;
    }

    void FScriptManager::handleQueryHostInfo(uint32_t clientId, const envelope_t &envelope)
    {
        FQueryHostInfoTask task;
        if (!this->parseRequest(clientId, envelope, task))
        {
            return;
        }

        FQueryHostInfoReply reply;
        reply.host = pApplication->hostManager()->hostInfo();
        this->sendReply(clientId, envelope, &reply);
    }

    void FScriptManager::handleCreateFastChannel(uint32_t clientId, const envelope_t &envelope)
    {
        FCreateFastChannelTask task;
        if (!this->parseRequest(clientId, envelope, task))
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

        const bool replied = this->sendReply(clientId, envelope, &reply);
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
        if (!this->parseRequest(clientId, envelope, task))
        {
            return;
        }
        pApplication->connectManager()->closeFastChannel(clientId);
    }

    bool FScriptManager::sendReply(uint32_t clientId, const envelope_t &request, const FReply *reply)
    {
        if (request.id == 0ULL)
        {
            return false;
        }
        const std::string payload = reply ? reply->stringify() : "Invalid control request";
        envelope_t frame = {};
        frame.type = ENVELOPE_MESSAGE_RESPONSE;
        frame.ctrl = static_cast<envelope_ctrl_t>(reply ? ENVELOPE_CTRL_NONE : ENVELOPE_CTRL_ERROR);
        frame.id = request.id;
        frame.seq = request.seq;
        frame.causalityId = request.causalityId;
        frame.flag = request.flag;
        frame.payload = payload.empty() ? NULL : reinterpret_cast<const uint8_t *>(payload.data());
        frame.payloadLen = static_cast<uint32_t>(payload.size());
        return pApplication->taskManager()->send(clientId, frame);
    }

} // namespace rapidlink
