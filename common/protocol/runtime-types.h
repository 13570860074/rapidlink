#ifndef RAPIDLINK_RUNTIME_TYPES_H
#define RAPIDLINK_RUNTIME_TYPES_H
#include <stdint.h>

/* 异步回调直接传递函数指针。内存布局和回调签名由双端共享，线协议独立演进。 */
#define RAPIDLINK_SDK_ABI_VERSION 1U
#define RAPIDLINK_SDK_ENVELOPE_VERSION 1U

#if defined(_WIN32)
#define RUNTIME_SDK_CALL __cdecl
#else
#define RUNTIME_SDK_CALL
#endif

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

/*
 * Host 和 Client 的 C ABI 共用这些结构。字段顺序和对齐须与 ctypes、C# 绑定保持一致。
 * clientId 是本端的连接标识。回复和取消时用本端回调收到的值，不能把它传给另一端使用。
 * 这些结构含进程内指针，线上帧由 Envelope 编解码器生成。
 */
#pragma pack(push, 8)

/**
 * 业务消息。回调参数及其载荷仅在本次回调内有效，延迟回复请保存 clientId、id、seq。
 * 同步返回的独立消息需使用对应运行时的 free 函数一次释放。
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

/** 宿主记录和字符串、元数据共用一块内存。按来源用 runtime_free 或 rl_client_free 释放整块快照。 */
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
    /** 目标连接 ID */
    uint32_t clientId;
    /** 业务标识 */
    uint32_t flag;
    /** 数据长度 */
    uint32_t payloadLen;
    /** 载荷，payloadLen 为 0 时可为 NULL */
    const uint8_t *payload;
} runtime_task_options_t;

/** 发送流消息的参数 */
typedef struct runtime_stream_options
{
    /** 目标连接 ID */
    uint32_t clientId;
    /** 流 id（打开新流时可填 0 自动分配，后续帧填同一 id） */
    uint64_t taskId;
    /** 业务标识（打开新流时填写，后续帧可填 0） */
    uint32_t flag;
    /** 流阶段：打开 / 数据 / 结束 */
    runtime_stream_type_t type;
    /** 数据长度 */
    uint32_t payloadLen;
    /** 载荷，payloadLen 为 0 时可为 NULL */
    const uint8_t *payload;
} runtime_stream_options_t;

/** 回复任务、流帧或事件的参数 */
typedef struct runtime_reply_options
{
    /** 目标连接 ID */
    uint32_t clientId;
    /** 收到的消息 id */
    uint64_t taskId;
    /** 原样带回收到的 seq，普通任务为 0 */
    uint64_t seq;
    /** 数据长度 */
    uint32_t payloadLen;
    /** 载荷，payloadLen 为 0 时可为 NULL */
    const uint8_t *payload;
} runtime_reply_options_t;

/** 取消任务或流的参数 */
typedef struct runtime_cancel_options
{
    /** 目标连接 ID */
    uint32_t clientId;
    /** 要取消的任务或流 id */
    uint64_t taskId;
    /** 要取消的帧序号（0 表示取消整个任务/流；非 0 表示仅取消该帧） */
    uint64_t seq;
    /** 附带数据长度 */
    uint32_t payloadLen;
    /** 附带数据，payloadLen 为 0 时可为 NULL */
    const uint8_t *payload;
} runtime_cancel_options_t;

/** 触发指定事件订阅的参数 */
typedef struct runtime_event_options
{
    /** 目标连接 ID */
    uint32_t clientId;
    /** 目标事件订阅 id */
    uint64_t eventId;
    /** 事件数据长度 */
    uint32_t payloadLen;
    /** 事件数据，payloadLen 为 0 时可为 NULL */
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
typedef void(RUNTIME_SDK_CALL *runtime_task_callback_t)(void *userData, uint32_t clientId,
                                                        const runtime_envelope_t *envelope);

/** 异步流消息回复回调（取消、断开或销毁时 envelope 为 NULL） */
typedef void(RUNTIME_SDK_CALL *runtime_stream_callback_t)(void *userData, uint32_t clientId,
                                                          const runtime_envelope_t *envelope);

/** 异步事件回复回调（取消、断开或销毁时 envelope 为 NULL） */
typedef void(RUNTIME_SDK_CALL *runtime_event_callback_t)(void *userData, uint32_t clientId,
                                                         const runtime_envelope_t *envelope);

/** 监听回调表。先整体清零，再填写 size 和需要的回调。一次注册的全部回调共用一个监听 ID。 */
typedef struct runtime_callbacks
{
    /** 结构体大小，固定填 sizeof(runtime_callbacks_t) */
    uint32_t size;

    /** 用户自定义上下文，会原样传给所有回调 */
    void *userData;

    /** 握手完成，可以通过此连接发送业务消息 */
    void(RUNTIME_SDK_CALL *onOpen)(void *userData, uint32_t clientId);

    /** 连接已断开，在途请求已结算 */
    void(RUNTIME_SDK_CALL *onClose)(void *userData, uint32_t clientId);

    /** 收到对端发来的任务请求 */
    void(RUNTIME_SDK_CALL *onTask)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

    /** 收到对端发来的流消息 */
    void(RUNTIME_SDK_CALL *onStream)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

    /** 收到事件。按位检查 ctrl，OPEN 表示订阅或更新，END 表示退订或断连，其余为触发。 */
    void(RUNTIME_SDK_CALL *onEvent)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

    /** 收到对端取消任务或流的通知 */
    void(RUNTIME_SDK_CALL *onCancel)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

    /** 收到未指定专属回调的回复消息 */
    void(RUNTIME_SDK_CALL *onReply)(void *userData, uint32_t clientId, const runtime_envelope_t *envelope);

    /** 移除监听或销毁后，最后一个持有该监听的派发快照释放时调用。可用于释放 userData，可置 NULL。 */
    void(RUNTIME_SDK_CALL *onDispose)(void *userData);

} runtime_callbacks_t;

/**
 * 同步调用前清零。可指定调用方拥有的 data 和 capacity，每层嵌套调用使用独立的输出区。
 * 成功时从 reply 读取完整结果，包括远端返回的 RUNTIME_CTRL_ERROR。
 * 载荷能放入 data 时，reply.payload 借用 data。空载荷的指针为 NULL。
 * 未提供 data 或空间不足时，overflow 持有独立的完整回复。原缓冲区不变，请求只执行一次。
 * 读完后用发起调用一端的 free 函数释放非空的 overflow，再复用此结构。
 */
typedef struct runtime_reply_buffer
{
    uint8_t *data;
    uint32_t capacity;
    runtime_envelope_t reply;
    runtime_envelope_t *overflow;
} runtime_reply_buffer_t;

#pragma pack(pop)

#ifdef __cplusplus
}
#endif
#endif
