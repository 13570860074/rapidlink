#ifndef RAPIDLINK_RUNTIME_SDK_H
#define RAPIDLINK_RUNTIME_SDK_H

#include <stdint.h>

/*
 * RapidLink Host 纯 C ABI 公开接口头文件。
 * 在初始化线程执行派发、业务调用和销毁。仅明确标注可跨线程的接口例外。
 * onWakeup 只负责唤醒所属线程，不能从唤醒回调中销毁运行时或卸载动态库。
 * 动态库仅导出 extern "C" 函数，跨编译器、跨 CRT 零 STL 耦合；C++ 封装见 runtime-sdk.hpp。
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

#if defined(_WIN32)
#define RUNTIME_SDK_CALL __cdecl
#else
#define RUNTIME_SDK_CALL
#endif

/** 当前 ABI 版本 */
#define RUNTIME_SDK_ABI_VERSION 1U

#ifdef __cplusplus
extern "C"
{
#endif

    /** 布尔类型 */
    typedef uint8_t runtime_sdk_bool_t;
    enum
    {
        RUNTIME_SDK_FALSE = 0,
        RUNTIME_SDK_TRUE = 1
    };

    /** SDK 业务消息类型。 */
    typedef uint16_t runtime_message_type_t;
    enum
    {
        RUNTIME_MESSAGE_REQUEST = 1,
        RUNTIME_MESSAGE_RESPONSE = 2,
        RUNTIME_MESSAGE_STREAM = 3,
        RUNTIME_MESSAGE_EVENT = 4,
        RUNTIME_MESSAGE_CANCEL = 5
    };

    /** 业务可见的控制位，运行时自行管理同步等待。 */
    typedef uint16_t runtime_envelope_ctrl_t;
    enum
    {
        RUNTIME_CTRL_NONE = 0,
        RUNTIME_CTRL_OPEN = 0x0001,
        RUNTIME_CTRL_END = 0x0002,
        RUNTIME_CTRL_ERROR = 0x0004,
        RUNTIME_CTRL_EXPECT_REPLY = 0x0010
    };

    /** 流消息类型 */
    typedef uint8_t runtime_stream_type_t;
    enum
    {
        /** 发送普通数据 */
        RUNTIME_STREAM_FRAME = 0,
        /** 打开一条新流 */
        RUNTIME_STREAM_OPEN = 1,
        /** 结束当前流 */
        RUNTIME_STREAM_END = 2
    };

    /** 外部主循环托管模式下跨线程唤醒主循环的通知回调（可能从任意后台线程调用，须保证线程安全） */
    typedef void(RUNTIME_SDK_CALL *runtime_wakeup_callback_t)(void *userData);

#pragma pack(push, 8)

    /**
     * 业务消息。回调参数及其载荷仅在本次回调内有效，延迟回复请保存 clientId、id、seq。
     * runtime_sync_* 返回的消息及载荷由调用方持有，用 runtime_free 一次释放。
     */
    typedef struct runtime_envelope
    {
        /** 业务消息类别，使用 RUNTIME_MESSAGE_* 常量区分。 */
        runtime_message_type_t type;
        /** 可组合的业务控制位。收到 RUNTIME_CTRL_EXPECT_REPLY 时须按原 id 和 seq 回复。 */
        runtime_envelope_ctrl_t ctrl;
        /** 任务、流或事件订阅 ID */
        uint64_t id;
        /** 回复时带回原值，取消时 0 表示整条任务或流 */
        uint64_t seq;
        /** 由业务双方约定的功能或事件标志。 */
        uint32_t flag;
        /** payload 的有效字节数，包含数据中的零字节。 */
        uint32_t payloadLen;
        /** 业务载荷指针，长度为 0 时可为 NULL。生命周期与所属消息一致。 */
        const uint8_t *payload;
    } runtime_envelope_t;

    /** 运行时初始化配置 */
    typedef struct runtime_init_options
    {
        /** 可选：宿主类型标识（UTF-8 以 '\0' 结尾，可为 NULL） */
        const char *hostType;
        /** 可选：宿主元数据的字节数 */
        uint32_t metadataSize;
        /** 可选：宿主元数据指针（metadataSize 为 0 时可为 NULL；最大 256 KB） */
        const uint8_t *metadata;
    } runtime_init_options_t;

    /** 在线宿主发现记录快照（由 runtime_list_hosts 返回，调用 runtime_free 一次性释放） */
    typedef struct runtime_host_info
    {
        /** 宿主业务监听端口 */
        int32_t hostPort;
        /** 宿主进程 PID */
        uint32_t processId;
        /** 宿主支持的 Envelope 协议版本 */
        uint32_t envelopeProtoVersion;
        /** 宿主类型标识（UTF-8 以 '\0' 结尾） */
        const char *hostType;
        /** 宿主元数据的字节数 */
        uint32_t metadataSize;
        /** 宿主元数据指针（metadataSize 为 0 时为 NULL） */
        const uint8_t *metadata;
    } runtime_host_info_t;

    /** 已连接客户端身份快照（由 runtime_client_info / runtime_list_clients 返回，调用 runtime_free 一次性释放） */
    typedef struct runtime_client_info
    {
        /** 宿主分配的客户端连接 id */
        uint32_t clientId;
        /** 客户端进程 PID（浏览器/WASM 等无原生 PID 环境为 0） */
        uint32_t processId;
        /** 协商生效的 Envelope 协议版本 */
        uint32_t envelopeProtoVersion;
        /** 客户端元数据的字节数 */
        uint32_t metadataSize;
        /** 客户端元数据指针（metadataSize 为 0 时为 NULL） */
        const uint8_t *metadata;
    } runtime_client_info_t;

    /** 发送普通任务的参数 */
    typedef struct runtime_task_options
    {
        /** 目标客户端 id */
        uint32_t clientId;
        /** 业务标识 */
        uint32_t flag;
        /** 数据长度 */
        uint32_t payloadLen;
        /** 数据内容（可为 NULL） */
        const uint8_t *payload;
    } runtime_task_options_t;

    /** 发送流消息的参数 */
    typedef struct runtime_stream_options
    {
        /** 目标客户端 id */
        uint32_t clientId;
        /** 流 id（打开新流时可填 0 自动分配，后续帧填同一 id） */
        uint64_t taskId;
        /** 业务标识（打开新流时填写，后续帧可填 0） */
        uint32_t flag;
        /** 流阶段：打开 / 数据 / 结束 */
        runtime_stream_type_t type;
        /** 数据长度 */
        uint32_t payloadLen;
        /** 数据内容（可为 NULL） */
        const uint8_t *payload;
    } runtime_stream_options_t;

    /** 回复任务或流消息的参数 */
    typedef struct runtime_reply_options
    {
        /** 目标客户端 id */
        uint32_t clientId;
        /** 要回复的任务或流 id */
        uint64_t taskId;
        /** 帧序号（回复普通任务填 0；回复流/事件消息填收到信封的 seq） */
        uint64_t seq;
        /** 数据长度 */
        uint32_t payloadLen;
        /** 数据内容（可为 NULL） */
        const uint8_t *payload;
    } runtime_reply_options_t;

    /** 取消任务或流的参数 */
    typedef struct runtime_cancel_options
    {
        /** 目标客户端 id */
        uint32_t clientId;
        /** 要取消的任务或流 id */
        uint64_t taskId;
        /** 要取消的帧序号（0 表示取消整个任务/流；非 0 表示仅取消该帧） */
        uint64_t seq;
        /** 附带数据长度 */
        uint32_t payloadLen;
        /** 附带数据（可为 NULL） */
        const uint8_t *payload;
    } runtime_cancel_options_t;

    /** 触发指定事件订阅的参数 */
    typedef struct runtime_event_options
    {
        /** 目标客户端 id */
        uint32_t clientId;
        /** 目标事件订阅 id */
        uint64_t eventId;
        /** 事件数据长度 */
        uint32_t payloadLen;
        /** 事件数据（可为 NULL） */
        const uint8_t *payload;
    } runtime_event_options_t;

    /** 查询到的单个事件订阅快照（含订阅时携带的 OPEN 信封字段与参数载荷） */
    typedef struct runtime_event_item
    {
        /** 订阅所属客户端 id */
        uint32_t clientId;
        /** 消息大类 */
        runtime_message_type_t type;
        /** 正交控制位图 */
        runtime_envelope_ctrl_t ctrl;
        /** 事件订阅唯一标识（eventId） */
        uint64_t id;
        /** 订阅帧序号 */
        uint64_t seq;
        /** 事件业务标识 */
        uint32_t flag;
        /** payload 的字节长度 */
        uint32_t payloadLen;
        /** 订阅过滤参数负载；payloadLen 为 0 时为 NULL */
        const uint8_t *payload;
    } runtime_event_item_t;

    /** 异步任务回复回调（取消、断开或销毁时 envelope 为 NULL） */
    typedef void(RUNTIME_SDK_CALL *runtime_task_callback_t)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

    /** 异步流消息回复回调（取消、断开或销毁时 envelope 为 NULL） */
    typedef void(RUNTIME_SDK_CALL *runtime_stream_callback_t)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

    /** 异步事件回复回调（取消、断开或销毁时 envelope 为 NULL） */
    typedef void(RUNTIME_SDK_CALL *runtime_event_callback_t)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

    /** 监听回调表。先整体清零，再填写 size 和需要的回调。一次注册的全部回调共用一个监听 ID。 */
    typedef struct runtime_callbacks
    {
        /** 结构体大小，固定填 sizeof(runtime_callbacks_t) */
        uint32_t size;

        /** 用户自定义上下文，会原样传给所有回调 */
        void *userData;

        /** 客户端已连接 */
        void(RUNTIME_SDK_CALL *onOpen)(void *userData, uint32_t clientId);

        /** 客户端已断开 */
        void(RUNTIME_SDK_CALL *onClose)(void *userData, uint32_t clientId);

        /** 收到客户端发来的任务请求 */
        void(RUNTIME_SDK_CALL *onTask)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

        /** 收到客户端发来的流消息 */
        void(RUNTIME_SDK_CALL *onStream)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

        /** 收到事件。按位检查 ctrl，OPEN 表示订阅或更新，END 表示退订或断连，其余为触发。 */
        void(RUNTIME_SDK_CALL *onEvent)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

        /** 收到客户端取消任务或流的通知 */
        void(RUNTIME_SDK_CALL *onCancel)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

        /** 收到未指定专属回调的回复消息 */
        void(RUNTIME_SDK_CALL *onReply)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

        /** 移除监听或销毁后，最后一个持有该监听的派发快照释放时调用。可用于释放 userData，可置 NULL。 */
        void(RUNTIME_SDK_CALL *onDispose)(void *userData);

    } runtime_callbacks_t;

#pragma pack(pop)

    /** 获取 ABI 版本号 */
    RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_abi_version(void);

    /** 获取通信协议版本号 */
    RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_envelope_version(void);

    /** 启动运行时服务（接入平台原生主循环：Windows HWND_MESSAGE / macOS CFRunLoop；options 可为 NULL） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init(const runtime_init_options_t *options);

    /** 由外部主循环托管。onWakeup 可在后台线程触发，只负责通知初始化线程执行 runtime_poll。options 和 onWakeup 均可为 NULL。 */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init_external(const runtime_init_options_t *options, runtime_wakeup_callback_t onWakeup, void *userData);

    /**
     * 在初始化线程清空监听并请求销毁。业务回调内调用时，实际销毁会延迟到最外层调用退出。
     * 调用方须等全部回调和运行时调用返回后，才能在所属线程卸载动态库。
     */
    RUNTIME_SDK_EXPORT void RUNTIME_SDK_CALL runtime_destroy(void);

    /** 在初始化线程非阻塞处理一轮就绪工作。有活动时返回 TRUE，外部主循环可继续调用直至空闲。 */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_poll(void);

    /** 查询主线程是否处于 runtime_sync_* 同步等待中。等待期间匹配异步回复，恢复正常调度后派发回调。 */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_is_in_sync_wait(void);

    /** 查询当前宿主的运行信息快照（未启动返回 FALSE；*outInfo 非 NULL 时须调用 runtime_free 释放） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_host_info(runtime_host_info_t **outInfo);

    /** 查询本机所有存活宿主列表（非空时须调用 runtime_free(outHosts) 释放） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_list_hosts(runtime_host_info_t **outHosts, uint32_t *outCount);

    /** 查询指定客户端的身份快照（onOpen 与 onClose 回调内均有效；*outInfo 非 NULL 时须调用 runtime_free 释放） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_client_info(uint32_t clientId, runtime_client_info_t **outInfo);

    /** 查询当前所有在线已握手客户端身份列表（非空时须调用 runtime_free(outClients) 释放） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_list_clients(runtime_client_info_t **outClients, uint32_t *outCount);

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

    /** 同步发送任务并等待回复（仅主线程调用；outReply 可为 NULL，非 NULL 时用完须调用 runtime_free 释放） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_task(const runtime_task_options_t *options, runtime_envelope_t **outReply);

    /** 异步发送任务，通过 callback 接收回复（callback 为 NULL 时由 onReply 接收）；成功返回非零任务 id，失败返回 0 */
    RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_async_task(const runtime_task_options_t *options, const runtime_task_callback_t *callback, void *userData);

    /** 发送流消息（不等待回复），成功返回流 id，失败返回 0 */
    RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_stream(const runtime_stream_options_t *options);

    /** 异步发送流消息，通过 callback 接收回复（callback 为 NULL 时由 onReply 接收） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_stream(const runtime_stream_options_t *options, const runtime_stream_callback_t *callback, void *userData);

    /** 同步发送流消息并等待回复（仅主线程调用；outReply 可为 NULL，非 NULL 时用完须调用 runtime_free 释放） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_stream(const runtime_stream_options_t *options, runtime_envelope_t **outReply);

    /** 触发指定事件订阅（不等待回复） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_event(const runtime_event_options_t *options);

    /** 查询指定事件的当前订阅数（flag=0 返回全部事件总数） */
    RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_event_count(uint32_t flag);

    /** 查询指定 flag 的全部事件订阅快照（flag=0 返回全部；非空时须调用 runtime_free 释放） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_event_envelopes(uint32_t flag, runtime_event_item_t **outItems, uint32_t *outCount);

    /** 异步触发指定事件订阅，通过 callback 接收回复（callback 为 NULL 时由 onReply 接收） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_event(const runtime_event_options_t *options, const runtime_event_callback_t *callback, void *userData);

    /** 同步触发指定事件订阅并等待回复（仅主线程调用；outReply 可为 NULL，非 NULL 时用完须调用 runtime_free 释放） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_event(const runtime_event_options_t *options, runtime_envelope_t **outReply);

    /** 释放 runtime_sync_task / runtime_sync_stream / runtime_sync_event / runtime_event_envelopes / runtime_host_info / runtime_list_hosts / runtime_client_info / runtime_list_clients 输出的对象 */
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
