/** 信封消息类型（对应 C ABI runtime_message_type_t / message_type_t） */
export enum RuntimeMessageType {
    /** 普通请求 */
    Request = 1,
    /** 请求/流/事件回复 */
    Response = 2,
    /** 流式帧 */
    Stream = 3,
    /** 事件订阅/退订/触发帧 */
    Event = 4,
    /** 取消帧 */
    Cancel = 5,
}

/** 信封控制位掩码（对应 C ABI runtime_envelope_ctrl_t / envelope_ctrl_t） */
export enum RuntimeEnvelopeCtrl {
    /** 无控制位 */
    None = 0x0000,
    /** 打开一条新流或新事件订阅 */
    Open = 0x0001,
    /** 结束当前流或退订事件 */
    End = 0x0002,
    /** 错误回复：仅用于 RESPONSE，表示对端处理当前请求、流帧或事件失败 */
    Error = 0x0004,
    /** 由运行时按调用入口管理的同步等待标识 */
    Sync = 0x0008,
    /** 标记该帧期望对端返回 RESPONSE 回复 */
    ExpectReply = 0x0010,
}

/** 流帧阶段类型（对应 C ABI runtime_stream_type_t） */
export enum RuntimeStreamType {
    /** 一帧数据 */
    Frame = 0,
    /** 打开流 */
    Open = 1,
    /** 结束流 */
    End = 2,
}

/** 运行时初始化参数（对应 C ABI runtime_init_options_t） */
export interface IRuntimeInitOptions {
    /** 可选：宿主类型标识（非空时在初始化阶段一并写入本地宿主注册表） */
    hostType?: string;
    /** 可选：初始宿主自定义元数据（支持 Uint8Array 或 UTF-8 字符串，最大 256 KB） */
    metadata?: Uint8Array | string | null;
}

/** 在线宿主发现记录快照（对应 C ABI runtime_host_info_t） */
export interface IRuntimeHostInfo {
    /** 宿主业务监听端口 */
    hostPort: number;
    /** 宿主进程 PID */
    processId: number;
    /** 宿主支持的 Envelope 协议版本 */
    envelopeProtoVersion: number;
    /** 宿主类型标识 */
    hostType: string;
    /** 宿主自定义元数据字节数组 */
    metadata: Uint8Array;
}

/** 已连接客户端身份快照（对应 C ABI runtime_client_info_t） */
export interface IRuntimeClientInfo {
    /** 宿主分配的客户端连接 ID */
    clientId: number;
    /** 客户端进程 PID（浏览器/WASM 等无原生 PID 环境为 0） */
    processId: number;
    /** 协商生效的 Envelope 协议版本 */
    envelopeProtoVersion: number;
    /** 客户端自定义元数据字节数组 */
    metadata: Uint8Array;
}

/** 原生 Runtime 回调交付的信封对象（与 @rapidlink/envelope IEnvelope 字段严格对齐） */
export interface IRuntimeEnvelope {
    version: number;
    type: RuntimeMessageType | number;
    ctrl: RuntimeEnvelopeCtrl | number;
    seq: number;
    id: number;
    flag: number;
    payload: Uint8Array;
}

/** 服务端发送普通请求参数 */
export interface IRuntimeTaskOptions {
    clientId: number;
    flag: number;
    payload?: Uint8Array | null;
    /** 可选：taskAsync 提交成功后同步回传分配的任务 ID（便于取消） */
    onTaskId?: (taskId: number) => void;
}

/** 服务端发送流式帧参数（OPEN 时 taskId 可为 0 表示自动分配） */
export interface IRuntimeStreamOptions {
    clientId: number;
    taskId?: number;
    type?: RuntimeStreamType;
    flag?: number;
    payload?: Uint8Array | null;
}

/** 服务端发送回复参数 */
export interface IRuntimeReplyOptions {
    clientId: number;
    taskId: number;
    seq?: number;
    payload?: Uint8Array | null;
}

/** 服务端发送取消帧参数 */
export interface IRuntimeCancelOptions {
    clientId: number;
    taskId: number;
    /** 可选：帧序号（0 表示取消整个任务/流；非 0 表示仅取消该帧） */
    seq?: number;
    payload?: Uint8Array | null;
}

/** 服务端触发指定事件订阅参数 */
export interface IRuntimeEventOptions {
    clientId: number;
    eventId: number;
    payload?: Uint8Array | null;
}

/** 查询到的事件订阅快照（对应 C ABI runtime_event_item_t） */
export interface IRuntimeEventItem {
    clientId: number;
    version: number;
    type: RuntimeMessageType | number;
    ctrl: RuntimeEnvelopeCtrl | number;
    seq: number;
    id: number;
    flag: number;
    payload: Uint8Array;
}

/** 单次异步请求回复回调（发送失败、取消、断连或销毁时 envelope 为 null） */
export type RuntimeAsyncCallback = (clientId: number, envelope: IRuntimeEnvelope | null) => void;

/** 批量注册的监听回调表（对齐 runtime-sdk.h runtime_callbacks_t） */
export interface IRuntimeCallbacks {
    onOpen?: (clientId: number) => void;
    onClose?: (clientId: number) => void;
    onTask?: (clientId: number, envelope: IRuntimeEnvelope) => void;
    onStream?: (clientId: number, envelope: IRuntimeEnvelope) => void;
    onEvent?: (clientId: number, envelope: IRuntimeEnvelope) => void;
    onCancel?: (clientId: number, envelope: IRuntimeEnvelope) => void;
    onReply?: (clientId: number, envelope: IRuntimeEnvelope) => void;
}

/** runtime_node 原生 N-API 绑定接口 */
export interface INativeRuntimeBinding {
    abiVersion(): number;
    envelopeVersion(): number;
    isInSyncWait(): boolean;
    hostInfo(): IRuntimeHostInfo | null;
    listHosts(): Array<IRuntimeHostInfo>;
    clientInfo(clientId: number): IRuntimeClientInfo | null;
    listClients(): Array<IRuntimeClientInfo>;
    closeClient(clientId: number): boolean;
    init(options?: IRuntimeInitOptions | null): boolean;
    destroy(): void;
    task(clientId: number, flag: number, payload?: Uint8Array | null): number;
    taskAsync(clientId: number, flag: number, payload?: Uint8Array | null, callback?: RuntimeAsyncCallback | null): number;
    taskSync(clientId: number, flag: number, payload?: Uint8Array | null): IRuntimeEnvelope | null;
    stream(clientId: number, taskId: number, type?: RuntimeStreamType, flag?: number, payload?: Uint8Array | null): number;
    streamAsync(clientId: number, taskId: number, type?: RuntimeStreamType, flag?: number, payload?: Uint8Array | null, callback?: RuntimeAsyncCallback | null): boolean;
    streamSync(clientId: number, taskId: number, type?: RuntimeStreamType, flag?: number, payload?: Uint8Array | null): IRuntimeEnvelope | null;
    reply(clientId: number, taskId: number, payload?: Uint8Array | null, seq?: number): boolean;
    replyError(clientId: number, taskId: number, payload?: Uint8Array | null, seq?: number): boolean;
    cancel(clientId: number, taskId: number, payload?: Uint8Array | null, seq?: number): boolean;
    eventCount(flag?: number): number;
    eventEnvelopes(flag?: number): Array<IRuntimeEventItem>;
    event(clientId: number, eventId: number, payload?: Uint8Array | null): boolean;
    eventAsync(clientId: number, eventId: number, payload?: Uint8Array | null, callback?: RuntimeAsyncCallback | null): boolean;
    eventSync(clientId: number, eventId: number, payload?: Uint8Array | null): IRuntimeEnvelope | null;
    onOpen(callback: ((clientId: number) => void) | null): void;
    onClose(callback: ((clientId: number) => void) | null): void;
    onTask(callback: ((clientId: number, envelope: IRuntimeEnvelope) => void) | null): void;
    onStream(callback: ((clientId: number, envelope: IRuntimeEnvelope) => void) | null): void;
    onEvent(callback: ((clientId: number, envelope: IRuntimeEnvelope) => void) | null): void;
    onCancel(callback: ((clientId: number, envelope: IRuntimeEnvelope) => void) | null): void;
    onReply(callback: ((clientId: number, envelope: IRuntimeEnvelope) => void) | null): void;
}
