#ifndef RUNTIMEINTERNAL_H
#define RUNTIMEINTERNAL_H

#include "runtime-sdk.h"

/** 标记当前主线程正在执行 Runtime 回调/轮询/同步等待栈，延迟期间调用的 runtime_destroy 避免 UAF */
struct FRuntimeActiveScope
{
    FRuntimeActiveScope();
    ~FRuntimeActiveScope();
};

/** 查询是否已请求延迟销毁（用于及时中断突发轮询循环） */
bool runtime_is_destroy_pending(void);

/** 派发客户端连接打开回调 */
void runtime_dispatch_open(uint32_t clientId);

/** 派发客户端连接断开回调 */
void runtime_dispatch_close(uint32_t clientId);

/** 派发客户端普通任务回调 */
void runtime_dispatch_task(uint32_t clientId, const envelope_t *envelope);

/** 派发客户端普通流消息回调 */
void runtime_dispatch_stream(uint32_t clientId, const envelope_t *envelope);

/** 派发客户端事件消息回调（订阅 OPEN / 退订或断连 END） */
void runtime_dispatch_event(uint32_t clientId, const envelope_t *envelope);

/** 派发未被 sync/async 消费的取消帧回调 */
void runtime_dispatch_cancel(uint32_t clientId, const envelope_t *envelope);

/** 派发未被 sync/async 消费的兜底回复回调 */
void runtime_dispatch_reply(uint32_t clientId, const envelope_t *envelope);

#endif
