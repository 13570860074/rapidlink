#ifndef RAPIDLINK_RUNTIME_SDK_H
#define RAPIDLINK_RUNTIME_SDK_H

#include <stdint.h>
#include "envelope.h"

#ifndef RAPIDLINK_RUNTIME_ENVELOPE_COMPAT_DEFINED
#define RAPIDLINK_RUNTIME_ENVELOPE_COMPAT_DEFINED
typedef envelope_bool_t runtime_envelope_bool_t;
typedef message_type_t runtime_message_type_t;
typedef envelope_ctrl_t runtime_envelope_ctrl_t;
typedef envelope_t runtime_envelope_t;
#define RUNTIME_ENVELOPE_FALSE ENVELOPE_FALSE
#define RUNTIME_ENVELOPE_TRUE ENVELOPE_TRUE
#define RUNTIME_MESSAGE_REQUEST ENVELOPE_MESSAGE_REQUEST
#define RUNTIME_MESSAGE_RESPONSE ENVELOPE_MESSAGE_RESPONSE
#define RUNTIME_MESSAGE_STREAM ENVELOPE_MESSAGE_STREAM
#define RUNTIME_MESSAGE_CANCEL ENVELOPE_MESSAGE_CANCEL
#define RUNTIME_MESSAGE_EVENT ENVELOPE_MESSAGE_EVENT
#define RUNTIME_CTRL_NONE ENVELOPE_CTRL_NONE
#define RUNTIME_CTRL_OPEN ENVELOPE_CTRL_OPEN
#define RUNTIME_CTRL_END ENVELOPE_CTRL_END
#define RUNTIME_CTRL_EXPECT_REPLY ENVELOPE_CTRL_EXPECT_REPLY
#endif

/*
 * RapidLink Host 纯 C ABI 公开接口头文件。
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

    /** 主线程事件循环派发模式 */
    typedef uint32_t runtime_dispatch_mode_t;
    enum
    {
        /** 默认：接入平台原生主循环自动派发（Windows HWND_MESSAGE / macOS GCD） */
        RUNTIME_DISPATCH_PLATFORM = 0,
        /** 外部主循环托管：后台有任务时触发 onWakeup，由宿主在主线程调用 runtime_poll() 排空 */
        RUNTIME_DISPATCH_EXTERNAL = 1,
        /** Runtime 自管主循环：主线程调用 runtime_run() 纯阻塞运行，跨线程调用 runtime_stop() 退出 */
        RUNTIME_DISPATCH_OWNED = 2
    };

    /** EXTERNAL 模式下跨线程唤醒主循环的通知回调（可能从任意后台线程调用，须保证线程安全） */
    typedef void(RUNTIME_SDK_CALL *runtime_wakeup_callback_t)(void *userData);

#pragma pack(push, 8)

    /** 运行时初始化配置（通过 size 支持向后兼容扩展） */
    typedef struct runtime_init_options
    {
        /** 结构体大小，固定填 sizeof(runtime_init_options_t) */
        uint32_t size;
        /** 主线程事件循环派发模式（默认 RUNTIME_DISPATCH_PLATFORM） */
        runtime_dispatch_mode_t dispatchMode;
        /** 可选：宿主类型名（非空时等价于提前调用 runtime_set_host_type） */
        const char *hostType;
        /** 仅 EXTERNAL 模式使用：跨线程唤醒回调（可为 NULL，表示由宿主自行驱动 runtime_poll） */
        runtime_wakeup_callback_t onWakeup;
        /** 传给 onWakeup 的用户上下文 */
        void *wakeupUserData;
        /** 可选：初始宿主自定义元数据字节指针 */
        const uint8_t *hostData;
        /** 初始宿主自定义元数据字节长度 */
        uint32_t hostDataLen;
        /** 显式 8 字节对齐保留字段（置 0） */
        uint32_t reserved;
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
        /** 自定义宿主数据长度 */
        uint32_t hostDataLen;
        /** 宿主类型标识（UTF-8 以 '\0' 结尾） */
        const char *hostType;
        /** 自定义宿主数据指针（hostDataLen 为 0 时为 NULL） */
        const uint8_t *hostData;
    } runtime_host_info_t;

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
        /** Envelope 协议版本 */
        uint32_t version;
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

    /** 监听回调表 */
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

        /** 收到客户端事件订阅/退订/断连事件（ctrl=OPEN 为订阅，ctrl=END 为退订或断连） */
        void(RUNTIME_SDK_CALL *onEvent)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

        /** 收到客户端取消任务或流的通知 */
        void(RUNTIME_SDK_CALL *onCancel)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

        /** 收到未指定专属回调的回复消息 */
        void(RUNTIME_SDK_CALL *onReply)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

        /** 监听被移除或销毁时的清理回调（可用于释放 userData，可置 NULL） */
        void(RUNTIME_SDK_CALL *onDispose)(void *userData);

    } runtime_callbacks_t;

#pragma pack(pop)

    /** 获取 ABI 版本号 */
    RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_abi_version(void);

    /** 获取通信协议版本号 */
    RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_envelope_version(void);

    /** 启动运行时服务（等价于 runtime_init_ex(NULL)，默认使用 RUNTIME_DISPATCH_PLATFORM 模式） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init(void);

    /** 带配置启动运行时服务（options 为 NULL 时等价于 runtime_init） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_init_ex(const runtime_init_options_t *options);

    /** 停止并销毁运行时服务（清空全部已注册监听，OWNED 模式下自动唤醒退出） */
    RUNTIME_SDK_EXPORT void RUNTIME_SDK_CALL runtime_destroy(void);

    /** 【EXTERNAL 模式】在主线程非阻塞排空一次就绪的连接/断开/入站消息；有活动返回 TRUE */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_poll(void);

    /** 【OWNED 模式】在主线程运行纯阻塞事件循环，直至其他线程或回调调用 runtime_stop() / runtime_destroy() */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_run(void);

    /** 【OWNED 模式】线程安全地请求退出 runtime_run() 并立即唤醒主线程 */
    RUNTIME_SDK_EXPORT void RUNTIME_SDK_CALL runtime_stop(void);

    /** 查询当前主线程是否正在执行 runtime_sync_* 同步等待（处于等待期间时宿主不能调度切上下文异步回调） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_is_in_sync_wait(void);

    /** 设置宿主类型名称 */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_set_host_type(const char *hostType);

    /** 设置或更新宿主自定义数据（data 为 NULL 且 dataLen 为 0 时清空；最大 256 KB） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_set_host_data(const uint8_t *data, uint32_t dataLen);

    /** 查询当前宿主已绑定的业务监听端口（未启动或未绑定时返回 0） */
    RUNTIME_SDK_EXPORT int32_t RUNTIME_SDK_CALL runtime_get_bound_port(void);

    /** 查询本机所有存活宿主列表（非空时须调用 runtime_free(outHosts) 释放） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_list_hosts(runtime_host_info_t **outHosts, uint32_t *outCount);

    /** 注册监听回调，成功返回非零监听 id，空回调或失败返回 0 */
    RUNTIME_SDK_EXPORT uint32_t RUNTIME_SDK_CALL runtime_on(const runtime_callbacks_t *callbacks);

    /** 移除指定监听 */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_off(uint32_t listenerId);

    /** 分配一个新的偶数任务或流 id */
    RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_next_task_id(void);

#if true
    /** 发送任务（不等待回复），成功返回任务 id，失败返回 0 */
    RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_task(const runtime_task_options_t *options);

    /** 同步发送任务并等待回复（仅主线程调用；outReply 可为 NULL，非 NULL 时用完须调用 runtime_free 释放） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_task(const runtime_task_options_t *options, runtime_envelope_t **outReply);

    /** 异步发送任务，通过 callback 接收回复（callback 为 NULL 时由 onReply 接收） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_task(const runtime_task_options_t *options, const runtime_task_callback_t *callback, void *userData);
#endif

#if true
    /** 发送流消息（不等待回复），成功返回流 id，失败返回 0 */
    RUNTIME_SDK_EXPORT uint64_t RUNTIME_SDK_CALL runtime_stream(const runtime_stream_options_t *options);

    /** 异步发送流消息，通过 callback 接收回复（callback 为 NULL 时由 onReply 接收） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_async_stream(const runtime_stream_options_t *options, const runtime_stream_callback_t *callback, void *userData);

    /** 同步发送流消息并等待回复（仅主线程调用；outReply 可为 NULL，非 NULL 时用完须调用 runtime_free 释放） */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_sync_stream(const runtime_stream_options_t *options, runtime_envelope_t **outReply);
#endif

#if true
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
#endif

    /** 释放 runtime_sync_task / runtime_sync_stream / runtime_sync_event / runtime_event_envelopes / runtime_list_hosts 输出的对象 */
    RUNTIME_SDK_EXPORT void RUNTIME_SDK_CALL runtime_free(const void *ptr);

    /** 回复客户端的任务、流或事件消息 */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_reply(const runtime_reply_options_t *options);

    /** 取消正在进行的任务或流 */
    RUNTIME_SDK_EXPORT runtime_sdk_bool_t RUNTIME_SDK_CALL runtime_cancel(const runtime_cancel_options_t *options);

#ifdef __cplusplus
}
#endif

#endif
