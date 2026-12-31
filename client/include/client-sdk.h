#ifndef RAPIDLINK_CLIENT_SDK_H
#define RAPIDLINK_CLIENT_SDK_H
#include "runtime-types.h"

/*
 * 每个动态库实例使用一个初始化线程。连接、收发、监听、轮询和销毁都由该线程执行。
 * 版本查询、宿主枚举和内存释放不依赖活动会话。回调中的消息及载荷只在该次回调内有效。
 * 失败时清空可写的结果指针、计数及回复字段，保留调用方缓冲区的 data 和 capacity。
 * 复用输出结构前需先释放上一次返回的独立结果。异步任务、流和事件直接接收回调函数指针。
 */

#define RL_CLIENT_ABI_VERSION RAPIDLINK_SDK_ABI_VERSION
#if defined(RL_CLIENT_BUILD) && defined(_WIN32)
#define RL_CLIENT_API __declspec(dllexport)
#elif defined(RL_CLIENT_BUILD) && defined(__GNUC__)
#define RL_CLIENT_API __attribute__((visibility("default")))
#else
#define RL_CLIENT_API
#endif

#ifdef __cplusplus
extern "C"
{
#endif
/** 握手完成后交付本地连接 ID。失败或在握手中销毁运行时，ID 为 0。 */
typedef void(RUNTIME_SDK_CALL *rl_client_connect_fn)(void *user, uint32_t clientId);

RL_CLIENT_API uint32_t RUNTIME_SDK_CALL rl_client_abi_version(void);
RL_CLIENT_API uint32_t RUNTIME_SDK_CALL rl_client_envelope_version(void);

/** 启动外部主循环。wake 可能在后台线程执行，只负责通知初始化线程调用 poll。可传 NULL 自行轮询。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_init_external(runtime_wakeup_callback_t wake, void *user);

/** 非阻塞处理一轮就绪工作。返回真表示本轮有活动，可继续调用直到空闲。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_poll(void);

/** 请求停止会话。在业务回调中调用时，资源释放推迟到最外层调用返回。 */
RL_CLIENT_API void RUNTIME_SDK_CALL rl_client_destroy(void);

/** 供加载器在卸载前使用。只有当前调用可完成销毁或尚未启动时才返回真。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_try_destroy(void);

/** 初始化后注册一组监听，返回非零监听 ID。失败返回 0。 */
RL_CLIENT_API uint32_t RUNTIME_SDK_CALL rl_client_on(const runtime_callbacks_t *callbacks);

/** 注销监听。正在派发的快照仍可调用它，释放 userData 请使用 onDispose。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_off(uint32_t listenerId);

/** 枚举本机在线宿主。用 rl_client_free 一次释放整个列表。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_list_hosts(runtime_host_info_t **items, uint32_t *count);

/** 返回真时，完成回调在初始化线程执行一次。user 必须保持有效至回调结束。返回假时不会回调。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_connect(uint32_t port, const uint8_t *metadata,
                                                                    uint32_t size, rl_client_connect_fn callback,
                                                                    void *user);

/** 查询已连接宿主的信息，使用 rl_client_free 释放返回的独立快照。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_host_info(uint32_t clientId, runtime_host_info_t **out);

/** 只关闭指定连接。关闭通知在已匹配的回复和其余请求的失败回调之后派发。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_close(uint32_t clientId);

/** 查询指定连接是否已启用共享内存快通道。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_is_fast_channel(uint32_t clientId);

/** 查询初始化线程是否正在同步等待。此时收到的同步反调需要当场回复或取消。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_is_in_sync_wait(void);

/** 单向提交任务。成功返回非零奇数 ID，失败返回 0。 */
RL_CLIENT_API uint64_t RUNTIME_SDK_CALL rl_client_task(const runtime_task_options_t *options);

/** 同步发送任务。out 为 NULL 时只等待。将 *out 清零可接收独立回复，也可预先填写 data 和 capacity。
 * 成功后读取 out->reply，读完仅用 rl_client_free 释放非空的 out->overflow。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_sync_task(const runtime_task_options_t *options,
                                                                      runtime_reply_buffer_t *out);

/** 受理成功返回任务 ID。指定回调时，取消或断连以空消息结算。未指定回调的正常回复由 onReply 接收。 */
RL_CLIENT_API uint64_t RUNTIME_SDK_CALL rl_client_async_task(const runtime_task_options_t *options,
                                                             runtime_task_callback_t callback, void *user);

/** 打开流时可令 taskId 为 0，后续帧使用返回的流 ID。同步和异步回复按流 ID 和帧序号匹配。 */
RL_CLIENT_API uint64_t RUNTIME_SDK_CALL rl_client_stream(const runtime_stream_options_t *options);

/** 等待当前帧的回复。非空的 *out 用 rl_client_free 释放。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_sync_stream(const runtime_stream_options_t *options,
                                                                        runtime_envelope_t **out);

/** 提交一帧并等待异步回复。返回假时不会调用专属回调。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_async_stream(const runtime_stream_options_t *options,
                                                                         runtime_stream_callback_t callback,
                                                                         void *user);

/** 同一连接、flag 和过滤字节共用事件 ID。每次成功登记都需对应一次退订。 */
RL_CLIENT_API uint64_t RUNTIME_SDK_CALL rl_client_subscribe(const runtime_task_options_t *options);

/** 释放一次订阅引用。最后一次才发送 END，提交失败可重试。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_unsubscribe(const runtime_event_options_t *options);

/** 单向触发指定订阅，沿用登记时的 eventId。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_event(const runtime_event_options_t *options);

/** 等待本次触发的回复。非空的 *out 用 rl_client_free 释放。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_sync_event(const runtime_event_options_t *options,
                                                                       runtime_envelope_t **out);

/** 触发事件并异步等待回复。返回假时不会调用专属回调。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_async_event(const runtime_event_options_t *options,
                                                                        runtime_event_callback_t callback, void *user);

/** 回复请求、流帧或事件，沿用收到的 id 和 seq。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_reply(const runtime_reply_options_t *options);

/** 发送带 RUNTIME_CTRL_ERROR 的回复，与正常回复共用一次回复资格。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_reply_error(const runtime_reply_options_t *options);

/** seq 为 0 时取消整个任务或流，非零时只取消匹配帧。 */
RL_CLIENT_API runtime_sdk_bool_t RUNTIME_SDK_CALL rl_client_cancel(const runtime_cancel_options_t *options);

/** 释放本库分配的同步结果、溢出回复或查询快照。允许传入 NULL。 */
RL_CLIENT_API void RUNTIME_SDK_CALL rl_client_free(const void *ptr);
#ifdef __cplusplus
}
#endif
#endif
