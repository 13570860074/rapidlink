#ifndef FTASK_STREAM_SERVICE_H
#define FTASK_STREAM_SERVICE_H

#include "protocol/runtime-types.h"
#include "envelope.h"
#include <cstddef>
#include <cstdint>

namespace rapidlink
{

    class FTaskManager;

    /** 流式消息服务（无状态，流 ID 与帧 seq 均通过 FTaskManager::nextId() 分配，仅主线程访问） */
    class FTaskStreamService
    {
      public:
        explicit FTaskStreamService(FTaskManager *taskManager);
        ~FTaskStreamService();

        FTaskStreamService(const FTaskStreamService &) = delete;
        FTaskStreamService &operator=(const FTaskStreamService &) = delete;

        /** 发送流消息（waitReply=true 时在主线程阻塞等待回复） */
        uint64_t stream(const runtime_stream_options_t &options, bool waitReply = false,
                        runtime_envelope_t **outReply = NULL);

        /** 异步发送流消息并可选注册单次回复回调 */
        bool asyncStream(const runtime_stream_options_t &options, runtime_stream_callback_t callback, void *userData);

      private:
        FTaskManager *m_taskManager;

        /** 校验参数并构造待发送的流信封 */
        bool buildEnvelope(const runtime_stream_options_t &options, bool expectReply, envelope_t &outEnvelope);
    };
} // namespace rapidlink

#endif
