#include "task-stream-service.h"
#include "task-manager.h"

namespace rapidlink
{

    FTaskStreamService::FTaskStreamService(FTaskManager *taskManager) : m_taskManager(taskManager) {}

    FTaskStreamService::~FTaskStreamService() {}

    /** 校验参数并构造待发送的流信封 */
    bool FTaskStreamService::buildEnvelope(const runtime_stream_options_t &options, bool expectReply,
                                           envelope_t &outEnvelope)
    {
        uint16_t baseCtrl = ENVELOPE_CTRL_NONE;
        switch (options.type)
        {
        case RUNTIME_STREAM_FRAME:
            baseCtrl = ENVELOPE_CTRL_NONE;
            break;
        case RUNTIME_STREAM_OPEN:
            baseCtrl = ENVELOPE_CTRL_OPEN;
            break;
        case RUNTIME_STREAM_END:
            baseCtrl = ENVELOPE_CTRL_END;
            break;
        default:
            return false;
        }

        if (options.clientId == 0U)
        {
            return false;
        }

        uint64_t id = options.taskId;
        if (id == 0ULL)
        {
            if (options.type != RUNTIME_STREAM_OPEN)
            {
                return false;
            }
            id = this->m_taskManager->nextId();
        }

        outEnvelope = {};
        outEnvelope.type = ENVELOPE_MESSAGE_STREAM;
        outEnvelope.ctrl =
            static_cast<uint16_t>(baseCtrl | (expectReply ? ENVELOPE_CTRL_EXPECT_REPLY : ENVELOPE_CTRL_NONE));
        outEnvelope.seq = this->m_taskManager->nextId();
        outEnvelope.id = id;
        outEnvelope.flag = options.flag;
        outEnvelope.payload = options.payload;
        outEnvelope.payloadLen = options.payloadLen;
        return true;
    }

    /** 发送流消息 */
    uint64_t FTaskStreamService::stream(const runtime_stream_options_t &options, bool waitReply,
                                        runtime_envelope_t **outReply)
    {
        envelope_t envelope = {};
        if (!this->buildEnvelope(options, waitReply, envelope))
        {
            return 0ULL;
        }

        if (waitReply)
        {
            return this->m_taskManager->sendSync(options.clientId, envelope, outReply) ? envelope.id : 0ULL;
        }

        return this->m_taskManager->send(options.clientId, envelope) ? envelope.id : 0ULL;
    }

    /** 异步发送流消息并可选注册单次回复回调 */
    bool FTaskStreamService::asyncStream(const runtime_stream_options_t &options, runtime_stream_callback_t callback,
                                         void *userData)
    {
        envelope_t envelope = {};
        if (!this->buildEnvelope(options, true, envelope))
        {
            return false;
        }

        return this->m_taskManager->sendAsync(options.clientId, envelope, callback, userData);
    }
} // namespace rapidlink
