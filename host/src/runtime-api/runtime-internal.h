#ifndef RUNTIMEINTERNAL_H
#define RUNTIMEINTERNAL_H

#include "runtime-sdk.h"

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
