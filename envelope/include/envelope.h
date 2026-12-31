#ifndef RAPIDLINK_ENVELOPE_ENVELOPE_H
#define RAPIDLINK_ENVELOPE_ENVELOPE_H

#include <stdint.h>

#if defined(_WIN32)
#define ENVELOPE_CALL __cdecl
#else
#define ENVELOPE_CALL
#endif

/** 线上版本和固定包头字节数，不含进程内 payload 指针。 */
#define ENVELOPE_PROTO_VERSION_V1 1U
#define ENVELOPE_HEADER_SIZE_VERSION1 48U

/** C API 布尔值 */
typedef uint8_t envelope_bool_t;
enum
{
    ENVELOPE_FALSE = 0,
    ENVELOPE_TRUE = 1
};

/** 协议消息大类（互斥） */
typedef uint16_t message_type_t;
enum
{
    /** 普通请求 */
    ENVELOPE_MESSAGE_REQUEST = 1,
    /** 处理结果或回执：通过非零 id 关联对应请求、流或事件 */
    ENVELOPE_MESSAGE_RESPONSE = 2,
    /** 流式数据：整条流共用同一个非零 id */
    ENVELOPE_MESSAGE_STREAM = 3,
    /** 事件消息：OPEN 订阅、NONE/EXPECT_REPLY 触发、END 退订或结束 */
    ENVELOPE_MESSAGE_EVENT = 4,
    /** 取消消息：通过非零 id 取消普通请求或流 */
    ENVELOPE_MESSAGE_CANCEL = 5
};

/** 正交控制位图（与业务 flag 完全隔离） */
typedef uint16_t envelope_ctrl_t;
enum
{
    /** 无特殊控制位：普通异步发送、正常回复、流中间帧或单向事件触发 */
    ENVELOPE_CTRL_NONE = 0x0000,
    /** 开启首帧：创建由 id 标识的流或事件订阅会话，可携带初始载荷 */
    ENVELOPE_CTRL_OPEN = 0x0001,
    /** 结束终帧：正常结束整条流或退订/结束事件，可携带最终载荷 */
    ENVELOPE_CTRL_END = 0x0002,
    /** 错误回复：仅用于 RESPONSE，表示对端处理当前请求、流帧或事件失败 */
    ENVELOPE_CTRL_ERROR = 0x0004,
    /** 发送端在同步等待本帧回复，仅在协商支持后与 EXPECT_REPLY 一起使用 */
    ENVELOPE_CTRL_SYNC = 0x0008,
    /** 需要回执：对端处理完当前帧后，必须返回同 id/seq 的 RESPONSE */
    ENVELOPE_CTRL_EXPECT_REPLY = 0x0010
};

/**
 * 常用 type / ctrl 组合：
 * REQUEST + None : 单向通知
 * REQUEST + ExpectReply : 普通请求-响应，等对端回同 id 的 RESPONSE
 * RESPONSE + Error : 请求/流帧/事件处理失败，返回同 id/seq 的错误载荷
 * STREAM + Open : 开启一条流（共用同一个 id）
 * STREAM + Open | ExpectReply : 开流并要求对端先回一帧 RESPONSE 确认
 * STREAM + None : 流内异步推送一帧数据
 * STREAM + ExpectReply : 流内步进帧，等对端处理完回同 id/seq 的 RESPONSE
 * STREAM + End : 流正常结束（谁发即关闭整条流）
 * EVENT + Open : 订阅一个事件（可携带过滤参数载荷）
 * EVENT + None : 单向触发事件
 * EVENT + ExpectReply : 同步/异步触发事件并要求对端回同 id/seq 的 RESPONSE
 * EVENT + End : 退订事件或宿主结束事件
 * CANCEL + None : 取消普通请求或提前中止流
 */

#pragma pack(push, 8)
typedef struct envelope
{
    /** Envelope 协议版本 */
    uint32_t version;
    /** 消息大类 */
    message_type_t type;
    /** 正交控制位图 */
    envelope_ctrl_t ctrl;
    /** 任务/流唯一标识 */
    uint64_t id;
    /** 流帧序号；普通请求为 0；流帧递增分配，回复原样带回） */
    uint64_t seq;
    /** 因果标识符，由运行时分配和传递 */
    uint64_t causalityId;
    /** 预留，运行时发送时置零 */
    uint64_t reserved;
    /** 业务标志 */
    uint32_t flag;
    /** payload 的字节长度 */
    uint32_t payloadLen;
    /** 不透明业务负载；payloadLen 为 0 时可为 NULL */
    const uint8_t *payload;
} envelope_t;
#pragma pack(pop)

#if defined(ENVELOPE_STATIC) || !defined(ENVELOPE_BUILD)
#define ENVELOPE_EXPORT
#elif defined(_WIN32) && defined(ENVELOPE_IMPLEMENTATION)
#define ENVELOPE_EXPORT __declspec(dllexport)
#elif defined(_WIN32)
#define ENVELOPE_EXPORT __declspec(dllimport)
#elif defined(__GNUC__)
#define ENVELOPE_EXPORT __attribute__((visibility("default")))
#else
#define ENVELOPE_EXPORT
#endif

#ifdef __cplusplus
extern "C"
{
#endif

/** 当前 Envelope 协议版本 */
ENVELOPE_EXPORT uint32_t ENVELOPE_CALL envelope_proto_version(void);

/** 获取头部长度（输入 0 返回当前协议版本的头部长度）*/
ENVELOPE_EXPORT uint32_t ENVELOPE_CALL envelope_header_size(const uint32_t version);

/** 读取包头版本 */
ENVELOPE_EXPORT uint32_t ENVELOPE_CALL envelope_payload_version(const uint8_t *data, uint32_t len);

/** 读取包头消息类型 */
ENVELOPE_EXPORT uint16_t ENVELOPE_CALL envelope_payload_type(const uint8_t *data, uint32_t len);

/** 读取包头控制位图 */
ENVELOPE_EXPORT uint16_t ENVELOPE_CALL envelope_payload_ctrl(const uint8_t *data, uint32_t len);

/** 读取包头 id */
ENVELOPE_EXPORT uint64_t ENVELOPE_CALL envelope_payload_id(const uint8_t *data, uint32_t len);

/** 读取包头流帧序号 seq */
ENVELOPE_EXPORT uint64_t ENVELOPE_CALL envelope_payload_seq(const uint8_t *data, uint32_t len);

/** 读取包头 flag */
ENVELOPE_EXPORT uint32_t ENVELOPE_CALL envelope_payload_flag(const uint8_t *data, uint32_t len);

/** 读取包头 causalityId */
ENVELOPE_EXPORT uint64_t ENVELOPE_CALL envelope_payload_causality_id(const uint8_t *data, uint32_t len);

/** 读取包头声明的 payload 长度 */
ENVELOPE_EXPORT uint32_t ENVELOPE_CALL envelope_payload_len(const uint8_t *data, uint32_t len);

/* 编解码接口 */

/**
 * 解码一个完整数据包。
 * envelope 由调用方提供；成功后 payload 借用 data，data 必须保持有效。
 * 失败时 envelope 被清零。
 */
ENVELOPE_EXPORT envelope_bool_t ENVELOPE_CALL envelope_decode(const uint8_t *data, uint32_t len, envelope_t *envelope);

/**
 * 仅将 48 字节信封头编码到调用方提供的缓冲区（用于 scatter-write 零拷贝直写共享内存）。
 * 返回写入的头部字节数（v1 为 48）；字段无效或缓冲区不足时返回 0。
 */
ENVELOPE_EXPORT uint32_t ENVELOPE_CALL envelope_encode_header(const envelope_t *envelope, uint8_t *outHeader,
                                                              uint32_t headerCap);

#ifdef __cplusplus
/**
 * 编码一帧。data 必须为 nullptr 或可由 delete[] 释放的数组首地址。
 * 调用前将 *written 设为数组容量，成功后它是本帧长度，失败时为 0。
 * 容量足够时原地复用，否则在新数组中完成编码后释放旧数组。载荷可与目标重叠。
 * 最终由调用方 delete[] 释放 data。请勿传入栈数组、容器或共享内存的地址。
 */
ENVELOPE_EXPORT envelope_bool_t ENVELOPE_CALL envelope_encode(const envelope_t *envelope, uint8_t *&data,
                                                              uint32_t *written);
}
#endif

#endif
