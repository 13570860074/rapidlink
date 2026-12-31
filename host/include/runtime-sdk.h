#ifndef RAPIDLINK_RUNTIME_SDK_H
#define RAPIDLINK_RUNTIME_SDK_H

#include <stdint.h>

/*
 * RapidLink Host 纯 C ABI 公开接口头文件。
 * 在初始化线程执行派发、业务调用和销毁。仅明确标注可跨线程的接口例外。
 * onWakeup 只负责唤醒所属线程，不能从唤醒回调中销毁运行时或卸载动态库。
 * 动态库仅导出 extern "C" 函数，跨编译器、跨 CRT 零 STL 耦合；C++ 封装见 runtime-sdk.hpp。
 * 失败时清空可写的结果指针、计数及回复字段，保留调用方缓冲区的 data 和 capacity。
 * 复用输出结构前需先释放上一次返回的独立结果。异步任务、流和事件直接接收回调函数指针。
 */

#if defined(RUNTIME_SDK_STATIC) || !defined(RUNTIME_SDK_BUILD)
#define RUNTIME_SDK_EXPORT
#elif defined(_WIN32)
#define RUNTIME_SDK_EXPORT __declspec(dllexport)
#elif defined(__GNUC__)
#define RUNTIME_SDK_EXPORT __attribute__((visibility("default")))
#else
#define RUNTIME_SDK_EXPORT
#endif

#include "runtime-types.h"
#define RUNTIME_SDK_ABI_VERSION RAPIDLINK_SDK_ABI_VERSION

#ifdef __cplusplus
extern "C"
{
#endif
/** 获取 ABI 版本号 */
RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_abi_version(void);

/** 获取通信协议版本号 */
RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_envelope_version(void);

/** 启动运行时服务（接入平台原生主循环：Windows HWND_MESSAGE / macOS CFRunLoop；options 可为 NULL） */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init(const runtime_init_options_t *options);

/** 由外部主循环托管。onWakeup 可在后台线程触发，只负责通知初始化线程执行 runtime_poll。options 和 onWakeup 均可为
 * NULL。 */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init_external(const runtime_init_options_t *options,
                                                                             runtime_wakeup_callback_t onWakeup,
                                                                             void *userData);

/**
 * 在初始化线程清空监听并请求销毁。业务回调内调用时，实际销毁会延迟到最外层调用退出。
 * 调用方须等全部回调和运行时调用返回后，才能在所属线程卸载动态库。
 */
RUNTIME_SDK_EXPORT void RUNTIME_SDK_CALL runtime_destroy(void);

/** 在初始化线程非阻塞处理一轮就绪工作。有活动时返回 TRUE，外部主循环可继续调用直至空闲。 */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_poll(void);

/** 查询指定连接是否已启用共享内存快通道。 */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_is_fast_channel(uint32_t clientId);

/** 查询主线程是否处于 runtime_sync_* 同步等待中。等待期间匹配异步回复，恢复正常调度后派发回调。 */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_is_in_sync_wait(void);

/** 查询当前宿主的运行信息快照（未启动返回 FALSE；*outInfo 非 NULL 时须调用 runtime_free 释放） */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_host_info(runtime_host_info_t **outInfo);

/** 查询本机所有存活宿主列表（非空时须调用 runtime_free(*outHosts) 释放） */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_list_hosts(runtime_host_info_t **outHosts,
                                                                          uint32_t *outCount);

/** 查询指定客户端的身份快照（onOpen 与 onClose 回调内均有效；*outInfo 非 NULL 时须调用 runtime_free 释放） */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_client_info(uint32_t clientId,
                                                                           runtime_client_info_t **outInfo);

/** 查询当前所有在线已握手客户端身份列表（非空时须调用 runtime_free(*outClients) 释放） */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_list_clients(runtime_client_info_t **outClients,
                                                                            uint32_t *outCount);

/** 主动断开指定客户端连接并触发内部清理与 onClose 通知（原生平台支持跨线程调用以唤醒阻塞中的主线程同步等待） */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_close_client(uint32_t clientId);

/** 注册监听回调，成功返回非零监听 id，空回调或失败返回 0。增删监听从下一次派发起生效，包括嵌套派发。 */
RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_on(const runtime_callbacks_t *callbacks);

/** 移除指定监听 */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_off(uint32_t listenerId);

/**
 * 任务、流和事件共用以下调用规则。
 * runtime_sync_* 按同步调用栈嵌套返回，同一调用链可跨连接同步反调。
 * 同步等待时收到的反向请求须在处理器返回前回复或取消，否则自动返回错误。
 * runtime_async_* 在同步等待和业务回调中先登记，恢复正常调度后发送并派发完成回调。
 * 提交失败不保留回调。延期发送失败时回调收到 NULL，无专属回调则通知 onCancel。
 * 单向消息直接发送。同一条流或订阅的单向、同步帧会先发出排队的前序帧。
 */
/** 发送任务（不等待回复），成功返回任务 id，失败返回 0 */
RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_task(const runtime_task_options_t *options);

/** 同步发送任务。out 为 NULL 时只等待。将 *out 清零可接收独立回复，也可预先填写 data 和 capacity。
 * 成功后读取 out->reply，读完仅用 runtime_free 释放非空的 out->overflow。 */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_task(const runtime_task_options_t *options,
                                                                         runtime_reply_buffer_t *out);

/** 异步发送任务，通过 callback 接收回复（callback 为 NULL 时由 onReply 接收）；成功返回非零任务 id，失败返回 0 */
RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_async_task(const runtime_task_options_t *options,
                                                                runtime_task_callback_t callback, void *userData);

/** 发送流消息（不等待回复），成功返回流 id，失败返回 0 */
RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_stream(const runtime_stream_options_t *options);

/** 异步发送流消息，通过 callback 接收回复（callback 为 NULL 时由 onReply 接收） */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_stream(const runtime_stream_options_t *options,
                                                                            runtime_stream_callback_t callback,
                                                                            void *userData);

/** 同步发送流消息并等待回复（仅主线程调用；outReply 可为 NULL，*outReply 非 NULL 时用完须调用
 * runtime_free(*outReply) 释放） */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_stream(const runtime_stream_options_t *options,
                                                                           runtime_envelope_t **outReply);

/** 触发指定事件订阅（不等待回复） */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_event(const runtime_event_options_t *options);

/** 查询指定事件的当前订阅数（flag=0 返回全部事件总数） */
RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_event_count(uint32_t flag);

/** 查询指定 flag 的全部事件订阅快照（flag=0 返回全部；非空时须调用 runtime_free 释放） */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_event_envelopes(uint32_t flag,
                                                                               runtime_event_item_t **outItems,
                                                                               uint32_t *outCount);

/** 异步触发指定事件订阅，通过 callback 接收回复（callback 为 NULL 时由 onReply 接收） */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_event(const runtime_event_options_t *options,
                                                                           runtime_event_callback_t callback,
                                                                           void *userData);

/** 同步触发指定事件订阅并等待回复（仅主线程调用；outReply 可为 NULL，*outReply 非 NULL 时用完须调用
 * runtime_free(*outReply) 释放） */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_event(const runtime_event_options_t *options,
                                                                          runtime_envelope_t **outReply);

/** 释放 runtime_sync_task 返回的 overflow，以及 runtime_sync_stream / runtime_sync_event / runtime_event_envelopes /
 * runtime_host_info / runtime_list_hosts / runtime_client_info / runtime_list_clients 输出的对象 */
RUNTIME_SDK_EXPORT void RUNTIME_SDK_CALL runtime_free(const void *ptr);

/** 回复客户端的任务、流或事件消息 */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_reply(const runtime_reply_options_t *options);

/** 以 ERROR 控制位（RUNTIME_CTRL_ERROR）回复客户端的任务、流或事件消息 */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_reply_error(const runtime_reply_options_t *options);

/** 取消正在进行的任务或流 */
RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_cancel(const runtime_cancel_options_t *options);

#ifdef __cplusplus
}
#endif

#endif
