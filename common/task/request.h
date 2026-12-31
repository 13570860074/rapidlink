#pragma once
#include "task-manager.h"
#include "dispatch/runtime-internal.h"

namespace rapidlink
{
    /** 三种任务发送方式共用字段和 ID 分配规则。 */
    inline envelope_t buildTaskEnvelope(FTaskManager &manager, const runtime_task_options_t &options, bool expectReply)
    {
        envelope_t envelope = {};
        envelope.type = ENVELOPE_MESSAGE_REQUEST;
        envelope.ctrl = static_cast<envelope_ctrl_t>(expectReply ? ENVELOPE_CTRL_EXPECT_REPLY : ENVELOPE_CTRL_NONE);
        envelope.id = manager.nextId();
        envelope.flag = options.flag;
        envelope.payload = options.payload;
        envelope.payloadLen = options.payloadLen;
        return envelope;
    }

    // 两端的 C 入口各自检查运行时和线程归属，以下函数统一处理参数、回调和输出的生命周期。
    // 保持内联，发送时只借用调用方的载荷。需要延期时由调度器保存副本。
    namespace task_api
    {
        inline uint64_t task(FTaskManager *tasks, const runtime_task_options_t *options)
        {
            if (!tasks || !options)
            {
                return 0;
            }
            const auto frame = buildTaskEnvelope(*tasks, *options, false);
            return tasks->send(options->clientId, frame) ? frame.id : 0;
        }

        inline uint64_t asyncTask(FTaskManager *tasks, const runtime_task_options_t *options,
                                  runtime_task_callback_t callback, void *user)
        {
            if (!tasks || !options)
            {
                return 0;
            }
            const auto frame = buildTaskEnvelope(*tasks, *options, true);
            // 未指定专属回调时仍要登记等待，匹配到的回复由 onReply 接收。
            return tasks->sendAsync(options->clientId, frame, callback, user) ? frame.id : 0;
        }

        inline bool syncTask(FTaskManager *tasks, const runtime_task_options_t *options, runtime_reply_buffer_t *out)
        {
            if (out)
            {
                // 清理上次的输出字段，保留调用方提供的可写区域。
                out->reply = {};
                out->overflow = nullptr;
                if (out->capacity && !out->data)
                {
                    return false;
                }
            }
            if (!tasks || !options)
            {
                return false;
            }
            FRuntimeActiveScope guard;
            const auto frame = buildTaskEnvelope(*tasks, *options, true);
            return tasks->sendSync(options->clientId, frame, out);
        }

        inline uint64_t stream(FTaskManager *tasks, const runtime_stream_options_t *options)
        {
            return tasks && options ? tasks->streamService()->stream(*options) : 0;
        }

        inline bool asyncStream(FTaskManager *tasks, const runtime_stream_options_t *options,
                                runtime_stream_callback_t callback, void *user)
        {
            return tasks && options && tasks->streamService()->asyncStream(*options, callback, user);
        }

        inline bool syncStream(FTaskManager *tasks, const runtime_stream_options_t *options, runtime_envelope_t **out)
        {
            if (out)
            {
                *out = nullptr;
            }
            if (!tasks || !options)
            {
                return false;
            }
            FRuntimeActiveScope guard;
            return tasks->streamService()->stream(*options, true, out) != 0;
        }

        /** 成功和错误回复都必须消耗同一个入站请求的回复资格。 */
        inline bool reply(FTaskManager *tasks, const runtime_reply_options_t *options, envelope_ctrl_t ctrl)
        {
            if (!tasks || !options)
            {
                return false;
            }
            envelope_t frame = {};
            frame.type = ENVELOPE_MESSAGE_RESPONSE;
            frame.ctrl = ctrl;
            frame.id = options->taskId;
            frame.seq = options->seq;
            frame.payload = options->payload;
            frame.payloadLen = options->payloadLen;
            return tasks->replyInbound(options->clientId, frame);
        }

        inline bool cancel(FTaskManager *tasks, const runtime_cancel_options_t *options)
        {
            if (!tasks || !options || !options->taskId)
            {
                return false;
            }
            envelope_t frame = {};
            frame.type = ENVELOPE_MESSAGE_CANCEL;
            frame.id = options->taskId;
            frame.seq = options->seq;
            frame.payload = options->payload;
            frame.payloadLen = options->payloadLen;
            return tasks->send(options->clientId, frame);
        }
    } // namespace task_api
} // namespace rapidlink
