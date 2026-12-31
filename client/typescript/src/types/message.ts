import { EnvelopeCtrl, EnvelopeType } from "@rapidlink/envelope";

/** 业务消息种类与 Envelope 共用编号，业务调用无需导入底层编解码器。 */
export { EnvelopeType as RuntimeMessageType };

/** 只公开业务可见的控制位。同步等待由调用入口决定。 */
export enum RuntimeEnvelopeCtrl {
    /** 单向数据帧，无附加控制位。 */
    None = EnvelopeCtrl.None,
    /** 打开流或登记、更新事件订阅。 */
    Open = EnvelopeCtrl.Open,
    /** 结束流或退订事件。 */
    End = EnvelopeCtrl.End,
    /** 对端返回了业务错误，错误详情由 payload 承载。 */
    Error = EnvelopeCtrl.Error,
    /** 对端等待回复，可用 reply 或 replyError 结束本次调用。 */
    ExpectReply = EnvelopeCtrl.ExpectReply,
}

/** 流的业务阶段，由 stream 系列入口转换为相应的控制位。 */
export enum RuntimeStreamType {
    /** 在已有流上发送数据，也是省略 type 时的默认阶段。 */
    Frame = 0,
    /** 打开流，允许自动分配任务 ID。 */
    Open = 1,
    /** 发送已有流的最后一帧。 */
    End = 2,
}

/** 监听器和等待接口收到的业务消息。 */
export interface IRuntimeEnvelope {
    /** 区分普通请求、回复、流、事件和取消通知。 */
    type: EnvelopeType;
    /** 业务控制位可组合，使用按位与检查 RuntimeEnvelopeCtrl 中的标记。 */
    ctrl: number;
    /** 任务、流或事件 ID。回复入站消息时作为 taskId 传回。 */
    id: number;
    /** 普通请求为 0，同一流或订阅的多次发送由此区分。回复时原样传回。 */
    seq: number;
    /** 业务双方约定的操作或事件类型，运行时不解析其业务含义。 */
    flag: number;
    /** 业务字节。空载荷为长度为 0 的数组，跨回调保存时建议复制。 */
    payload: Uint8Array;
}

/** 通用 send 系列共用的业务参数，连接版本和调用链由运行时补齐。 */
interface IMessageOptions {
    /** 按需组合业务控制位。等待入口自动设置 ExpectReply。 */
    ctrl?: number;
    /** 流或事件发送时可省略，由运行时分配。回复和按帧取消时使用原序号。 */
    seq?: number;
    /** 业务标志，省略时编码为 0。 */
    flag?: number;
    /** 省略或传入 null 表示空载荷。 */
    payload?: Uint8Array | null;
}

/** 等待回复的请求、流和事件。仅新请求及 OPEN 帧可自动分配 ID。 */
export type IRuntimeWaitOptions = IMessageOptions & (
    | { type: EnvelopeType.Request; id?: number }
    | { type: EnvelopeType.Stream | EnvelopeType.Event; id: number }
    // 0x0011 为 Open | ExpectReply，普通等待入口会自动设置 ExpectReply。
    | { type: EnvelopeType.Stream | EnvelopeType.Event; ctrl: RuntimeEnvelopeCtrl.Open | EnvelopeCtrl.Open | 0x0011; id?: number }
);

/** 单向 send 也可用于回复和取消，此时必须指定目标 ID。 */
export type IRuntimeSendOptions = IRuntimeWaitOptions | (
    IMessageOptions & { type: EnvelopeType.Response | EnvelopeType.Cancel; id: number }
);

/** 异步业务调用的单次完成回调。已提交的请求取消、断连或发送失败时 reply 为 null。 */
export type RuntimeAsyncCallback = (reply: IRuntimeEnvelope | null) => void;

/** 业务调用的目标连接由适配器固定。 */
interface IClientMessage {
    /** 交给对端的业务字节，省略或填写 null 时发送空载荷。 */
    payload?: Uint8Array | null;
}

/** 普通任务参数，任务 ID 由运行时分配。 */
export interface IRuntimeTaskOptions extends IClientMessage {
    /** 与宿主约定的业务操作编号。 */
    flag: number;
}

/** 异步任务可在收到回复前取得 ID，便于主动取消。 */
export interface IRuntimeAsyncTaskOptions extends IRuntimeTaskOptions {
    /** taskAsync 提交成功后立即提供任务 ID，可用于取消。 */
    onTaskId?: (taskId: number) => void;
}

/** 打开流可省略 taskId，普通帧和结束帧必须指定已有的流 ID。 */
export type IRuntimeStreamOptions = IClientMessage & { flag?: number } & (
    | { type: RuntimeStreamType.Open; taskId?: number }
    | { type?: RuntimeStreamType.Frame | RuntimeStreamType.End; taskId: number }
);

/** 客户端向宿主触发事件或请求退订时使用的参数。 */
export interface IRuntimeEventOptions extends IClientMessage {
    /** 订阅 ID，与 onEvent 返回的本地监听 ID 分开使用。 */
    eventId: number;
    /** 省略或为 0 时，宿主沿用该连接上已登记的订阅 flag。 */
    flag?: number;
}

/** 返回字节参与本帧回执。没有返回值时保留之前回调的结果。 */
export type RuntimeEventHandler = (message: IRuntimeEnvelope) => Uint8Array | void | Promise<Uint8Array | void>;

/** 登记或更新宿主订阅，payload 可携带业务约定的过滤条件。 */
export interface IRuntimeSubscriptionOptions extends IClientMessage {
    /** 宿主用来区分事件种类的业务标志。 */
    flag: number;
    /** 省略时按 flag 和载荷字节复用订阅，指定时更新独占的原始订阅。 */
    eventId?: number;
}

/** 回复一条需要回执的入站消息，连接、ID 和序号必须对应同一帧。 */
export interface IRuntimeReplyOptions extends IClientMessage {
    /** 收到的消息中的 id，流和事件也使用此字段。 */
    taskId: number;
    /** 回复流或事件时原样传回收到的 seq。 */
    seq?: number;
}

/** 按任务 ID 或指定帧取消，作用范围限于当前适配器。 */
export interface IRuntimeCancelOptions extends IClientMessage {
    /** 需要取消的任务、流或事件 ID。 */
    taskId: number;
    /** 省略或填 0 取消整个任务或流，非零值只取消该帧。 */
    seq?: number;
}
