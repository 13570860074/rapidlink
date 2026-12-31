#ifndef RUNTIMEINTERNAL_H
#define RUNTIMEINTERNAL_H

#include "protocol/runtime-types.h"
#include "envelope.h"

/** 只借用载荷，所有回调和同步结果在 SDK 边界使用同一字段映射。 */
inline runtime_envelope_t runtime_message_view(const envelope_t &frame)
{
    const uint16_t mask = RUNTIME_CTRL_OPEN | RUNTIME_CTRL_END | RUNTIME_CTRL_ERROR | RUNTIME_CTRL_EXPECT_REPLY;
    return {frame.type,   static_cast<uint16_t>(frame.ctrl & mask), frame.id, frame.seq, frame.flag, frame.payloadLen,
            frame.payload};
}

/**
 * 业务回调可能请求销毁运行时。每端维护自己的调用深度，最外层退出后才能释放仍在使用的对象。
 * 同步等待会派发反调，同样需要持有此守卫。
 */
struct FRuntimeActiveScope
{
    FRuntimeActiveScope();
    ~FRuntimeActiveScope();
    FRuntimeActiveScope(const FRuntimeActiveScope &) = delete;
    FRuntimeActiveScope &operator=(const FRuntimeActiveScope &) = delete;
};

/** 查询是否已请求延迟销毁（用于及时中断突发轮询循环） */
bool runtime_is_destroy_pending(void);

/** 连接登记完成后通知监听器 */
void runtime_dispatch_open(uint32_t clientId);

/** 在移除连接记录前通知监听器 */
void runtime_dispatch_close(uint32_t clientId);

/** 派发对端的任务请求 */
void runtime_dispatch_task(uint32_t clientId, const envelope_t *envelope);

/** 派发对端的流帧 */
void runtime_dispatch_stream(uint32_t clientId, const envelope_t *envelope);

/** 派发订阅、事件触发和退订或断连通知。 */
void runtime_dispatch_event(uint32_t clientId, const envelope_t *envelope);

/** 派发未被 sync/async 消费的取消帧回调 */
void runtime_dispatch_cancel(uint32_t clientId, const envelope_t *envelope);

/** 派发未被 sync/async 消费的兜底回复回调 */
void runtime_dispatch_reply(uint32_t clientId, const envelope_t *envelope);

#endif
