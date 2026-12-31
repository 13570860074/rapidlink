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

/** 回调与同步、异步调用返回的业务消息 */
export interface IRuntimeEnvelope {
    /** 业务消息类别，用于区分请求、回复、流、事件和取消。 */
    type: RuntimeMessageType;
    /** 业务控制位，可按位组合。判断是否需要回复请检查 RuntimeEnvelopeCtrl.ExpectReply。 */
    ctrl: number;
    /** 普通任务为 0，流和事件的每次发送各有序号，回复时原样传回。 */
    seq: number;
    /** 任务、流或事件订阅 ID。回复时作为 taskId 传回。 */
    id: number;
    /** 双方约定的业务标志，例如命令编号或事件类型。 */
    flag: number;
    /** 本帧的业务字节。订阅快照中保存的是登记时的过滤参数。 */
    payload: Uint8Array;
}

/** 服务端发送普通请求参数 */
export interface IRuntimeTaskOptions {
    /** 目标客户端的连接 ID，取自 onOpen 或 listClients。 */
    clientId: number;
    /** 与插件约定的任务编号，用于选择对端的业务处理器。 */
    flag: number;
    /** 请求参数，省略或传入 null 时发送空载荷。 */
    payload?: Uint8Array | null;
}

/** 异步任务参数。可在收到回复前取得任务 ID 并取消该次请求。 */
export interface IRuntimeAsyncTaskOptions extends IRuntimeTaskOptions {
    /** taskAsync 提交成功后同步回传分配的任务 ID（便于取消） */
    onTaskId?: (taskId: number) => void;
}

/** 服务端发送流式帧参数（OPEN 时 taskId 可为 0 表示自动分配） */
export type IRuntimeStreamOptions = {
    /** 目标连接，后续帧须沿用打开流时的 clientId。 */
    clientId: number;
    /** 当前帧的业务标志，省略时使用 0。 */
    flag?: number;
    /** 当前帧的业务字节，结束流时也可以携带数据。 */
    payload?: Uint8Array | null;
} & (
    /** 打开流，可指定 ID 或由宿主自动分配。 */
    | { type: RuntimeStreamType.Open; taskId?: number }
    /** 普通帧和结束帧使用已有的流 ID，省略 type 表示普通帧。 */
    | { type?: RuntimeStreamType.Frame | RuntimeStreamType.End; taskId: number }
);

/** 服务端发送回复参数 */
export interface IRuntimeReplyOptions {
    /** 原消息的来源连接，须与收到消息时的 clientId 一致。 */
    clientId: number;
    /** 原消息的 id，也适用于流和事件。 */
    taskId: number;
    /** 原消息的 seq。普通请求可省略，流或事件需原样传回。 */
    seq?: number;
    /** 成功结果或错误详情，具体格式由业务双方约定。 */
    payload?: Uint8Array | null;
}

/** 服务端发送取消帧参数 */
export interface IRuntimeCancelOptions {
    /** 取消操作只影响该连接。 */
    clientId: number;
    /** 要取消的任务、流或事件 ID。 */
    taskId: number;
    /** 可选：帧序号（0 表示取消整个任务/流；非 0 表示仅取消该帧） */
    seq?: number;
    /** 可选的取消原因，由接收方按约定解析。 */
    payload?: Uint8Array | null;
}

/** 服务端触发指定事件订阅参数 */
export interface IRuntimeEventOptions {
    /** 已登记订阅的客户端连接 ID。 */
    clientId: number;
    /** 订阅快照中的 id，与 clientId 一起定位订阅。 */
    eventId: number;
    /** 本次推送的内容，独立于订阅时保存的过滤参数。 */
    payload?: Uint8Array | null;
}

/** 查询到的事件订阅快照（对应 C ABI runtime_event_item_t） */
export interface IRuntimeEventItem extends IRuntimeEnvelope {
    /** 订阅所属连接。不同连接可以使用相同的事件 ID。 */
    clientId: number;
}

/** 单次完成回调。已提交的调用失败、取消或断连时收到 null。提交失败时不登记回调。 */
export type RuntimeAsyncCallback = (clientId: number, envelope: IRuntimeEnvelope | null) => void;

/** 批量注册的监听回调表（对齐 runtime-sdk.h runtime_callbacks_t） */
export interface IRuntimeCallbacks {
    /** 客户端握手完成，此时可用 clientInfo 查询身份。 */
    onOpen?: (clientId: number) => void;
    /** 客户端已离线。回调期间仍可查到身份，返回后删除快照。 */
    onClose?: (clientId: number) => void;
    /** 收到普通任务，含 ExpectReply 时需回复或取消。 */
    onTask?: (clientId: number, envelope: IRuntimeEnvelope) => void;
    /** 收到流帧。按 Open 和 End 区分阶段，按 id 和 seq 回复。 */
    onStream?: (clientId: number, envelope: IRuntimeEnvelope) => void;
    /** 收到订阅、更新、触发或退订。断连时仍有效的订阅也会收到 End。 */
    onEvent?: (clientId: number, envelope: IRuntimeEnvelope) => void;
    /** 收到未被专属等待回调处理的取消通知。 */
    onCancel?: (clientId: number, envelope: IRuntimeEnvelope) => void;
    /** 收到匹配了异步请求但没有专属回调的回复。 */
    onReply?: (clientId: number, envelope: IRuntimeEnvelope) => void;
}

/** runtime_node 原生 N-API 绑定接口 */
export interface INativeRuntimeBinding {
    /** 原生运行库 ABI 版本，用于检查绑定是否匹配。 */
    abiVersion(): number;
    /** 原生运行库支持的 Envelope 协议版本。 */
    envelopeVersion(): number;
    /** 当前线程是否正在等待同步回复。重入时应在业务处理器返回前回复。 */
    isInSyncWait(): boolean;
    isFastChannel(clientId: number): boolean;
    /** 本宿主的发现记录，尚未启动时为 null。 */
    hostInfo(): IRuntimeHostInfo | null;
    /** 枚举本机已登记的在线宿主，同一类型可能有多个进程。 */
    listHosts(): Array<IRuntimeHostInfo>;
    /** 按连接 ID 查询身份。断连时可在 onClose 中最后一次读取。 */
    clientInfo(clientId: number): IRuntimeClientInfo | null;
    /** 枚举已完成握手的在线连接，排除正在关闭的客户端。 */
    listClients(): Array<IRuntimeClientInfo>;
    /** 请求断开指定客户端，返回是否受理。 */
    closeClient(clientId: number): boolean;
    /** 启动宿主服务，可同时登记宿主类型和元数据。 */
    init(options?: IRuntimeInitOptions | null): boolean;
    /** 关闭宿主、注销发现记录并释放原生资源。 */
    destroy(): void;
    /** 单向提交任务，返回任务 ID，失败为 0。 */
    task(clientId: number, flag: number, payload?: Uint8Array | null): number;
    /** 异步任务返回分配的 ID，0 表示提交失败。回调省略时由 onReply 接收匹配的回复。 */
    taskAsync(clientId: number, flag: number, payload?: Uint8Array | null, callback?: RuntimeAsyncCallback | null): number;
    /** 等待指定客户端的任务回复。业务错误保留在回复的 Error 位中。 */
    taskSync(clientId: number, flag: number, payload?: Uint8Array | null, destination?: Uint8Array): IRuntimeEnvelope | null;
    /** 单向发送流帧。打开流时可传 taskId 为 0，成功返回实际流 ID。 */
    stream(clientId: number, taskId: number, type?: RuntimeStreamType, flag?: number, payload?: Uint8Array | null): number;
    /** 异步提交一帧，返回是否受理。完成回调只对应这一帧。 */
    streamAsync(clientId: number, taskId: number, type?: RuntimeStreamType, flag?: number, payload?: Uint8Array | null, callback?: RuntimeAsyncCallback | null): boolean;
    /** 在当前线程等待该流帧的回复，失败或取消时返回 null。 */
    streamSync(clientId: number, taskId: number, type?: RuntimeStreamType, flag?: number, payload?: Uint8Array | null): IRuntimeEnvelope | null;
    /** 按来源连接、原消息 ID 和序号发送一次成功回复。 */
    reply(clientId: number, taskId: number, payload?: Uint8Array | null, seq?: number): boolean;
    /** 使用同一回复资格发送错误详情，不可再为该帧回复成功。 */
    replyError(clientId: number, taskId: number, payload?: Uint8Array | null, seq?: number): boolean;
    /** 取消任务或指定帧，seq 为 0 时取消该 ID 下的全部帧。 */
    cancel(clientId: number, taskId: number, payload?: Uint8Array | null, seq?: number): boolean;
    /** 按业务标志统计订阅，0 表示全部。 */
    eventCount(flag?: number): number;
    /** 获取包含客户端 ID 和过滤载荷的订阅快照，后续变更需重新查询。 */
    eventEnvelopes(flag?: number): Array<IRuntimeEventItem>;
    /** 单向推送给已登记的订阅，找不到目标时返回 false。 */
    event(clientId: number, eventId: number, payload?: Uint8Array | null): boolean;
    /** 向指定订阅异步推送并请求回执，返回是否提交成功。 */
    eventAsync(clientId: number, eventId: number, payload?: Uint8Array | null, callback?: RuntimeAsyncCallback | null): boolean;
    /** 向指定订阅同步推送并等待本次触发的回复。 */
    eventSync(clientId: number, eventId: number, payload?: Uint8Array | null): IRuntimeEnvelope | null;
    /** 设置原生连接打开回调。以下 on 系列传入 null 可解除对应回调。 */
    onOpen(callback: ((clientId: number) => void) | null): void;
    /** 设置原生关闭回调，订阅清理先于此通知。 */
    onClose(callback: ((clientId: number) => void) | null): void;
    /** 设置普通请求的入站回调。 */
    onTask(callback: ((clientId: number, envelope: IRuntimeEnvelope) => void) | null): void;
    /** 设置流帧的入站回调，打开、数据和结束帧共用此入口。 */
    onStream(callback: ((clientId: number, envelope: IRuntimeEnvelope) => void) | null): void;
    /** 设置订阅变更和事件触发的入站回调。 */
    onEvent(callback: ((clientId: number, envelope: IRuntimeEnvelope) => void) | null): void;
    /** 设置未由专属回调处理的取消通知入口。 */
    onCancel(callback: ((clientId: number, envelope: IRuntimeEnvelope) => void) | null): void;
    /** 设置没有专属回调时的回复入口。 */
    onReply(callback: ((clientId: number, envelope: IRuntimeEnvelope) => void) | null): void;
}
