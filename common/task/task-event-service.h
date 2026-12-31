#ifndef FTASK_EVENT_SERVICE_H
#define FTASK_EVENT_SERVICE_H

#include "protocol/runtime-types.h"
#include "envelope.h"
#include <cstdint>
#include <vector>

namespace rapidlink
{

    class FTaskManager;

    /** 事件订阅与触发服务（仅主线程访问，无锁） */
    class FTaskEventService
    {
      public:
        explicit FTaskEventService(FTaskManager *taskManager);
        ~FTaskEventService();

        FTaskEventService(const FTaskEventService &) = delete;
        FTaskEventService &operator=(const FTaskEventService &) = delete;

      private:
        /** 已登记的事件订阅项（保留订阅时的完整 OPEN 信封与过滤参数载荷） */
        struct FEventSubscription
        {
            uint32_t clientId = 0U;
            envelope_t envelope = {};
            std::vector<uint8_t> payload;
        };

      private:
        /** 任务管理器 */
        FTaskManager *m_taskManager;

        /** 已登记的事件订阅表（仅主线程访问，无锁） */
        std::vector<FEventSubscription> m_events;

        /** 按 (clientId, eventId) 查找已登记订阅 */
        std::vector<FEventSubscription>::iterator findSubscription(uint32_t clientId, uint64_t eventId);

        /** 按订阅快照构造事件帧，调用方不跨派发持有订阅迭代器。 */
        bool buildEnvelope(const runtime_event_options_t &options, bool expectReply, envelope_t &envelope);

      public:
        /** 处理订阅、触发和退订，并派发 onEvent。 */
        void handleEvent(uint32_t clientId, const envelope_t *envelope);

        /** 清理断开连接的全部事件订阅并逐个派发 EVENT | END 到 onEvent */
        void unregisterClient(uint32_t clientId);

        /** 查询指定事件当前订阅数（flag=0 返回全部事件总数） */
        uint32_t eventCount(uint32_t flag);

        /** 查询指定 flag 的全部事件订阅快照（flag=0 返回全部，单块连续分配，须调用 runtime_free 释放） */
        bool eventEnvelopes(uint32_t flag, runtime_event_item_t **outItems, uint32_t *outCount);

        /** 单向触发指定事件订阅 */
        bool emit(const runtime_event_options_t &options);

        /** 异步触发指定事件订阅并可选注册回复回调 */
        bool asyncEmit(const runtime_event_options_t &options, runtime_event_callback_t callback, void *userData);

        /** 同步触发指定事件订阅并在主线程等待回复 */
        bool syncEmit(const runtime_event_options_t &options, runtime_envelope_t **outReply);
    };
} // namespace rapidlink

#endif
