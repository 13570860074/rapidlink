/** 原生连接通道协商后返回的宿主运行信息 */
export interface INativeRunHostApp {
    /** 连接目标的本地监听端口。 */
    hostPort: number;
    /** 握手返回的宿主类型，同类型实例可以共存。 */
    hostType: string;
    /** 宿主进程 ID，用于识别运行中的宿主实例。 */
    processId: number;
    /** 当前连接协商使用的 Envelope 版本。 */
    envelopeProtoVersion: number;
    /** 宿主是否支持同步调用标记，仅供任务层调度使用。 */
    syncFlag?: boolean;
    /** 宿主随握手返回的自定义元数据。 */
    metadata?: Uint8Array;
}

/**
 * 原生连接绑定（对应 ConnectManager 的宿主通道接口）。
 * 连接事件由 native 主线程调度器驱动，业务层不直接接触线程和事件泵。
 */
export interface INativeConnectionBinding {
    /** Client 原生绑定接口版本。 */
    abiVersion(): number;
    /** 编译原生模块时链接的 Envelope 协议版本。 */
    envelopeVersion(): number;
    /** 为当前 Node 环境初始化原生连接服务。 */
    init(): void;
    /** 在最后一个使用者退出时释放共享的原生连接服务。 */
    destroy(): void;

    /** 正式连接自动完成传输升级；probe=true 仅探测 WebSocket，不启用共享内存。 */
    bindChannel(
        port: number,
        callback: (clientId: number, app: INativeRunHostApp | null) => void,
        probe?: boolean,
        metadata?: Uint8Array,
    ): void;
    /** 关闭指定连接，其他连接仍由各自的 Runtime 管理。 */
    closeChannel(clientId: number): void;
    /** 提交已编码的完整帧。返回值表示本地发送结果。 */
    sendMsg(clientId: number, data: Uint8Array): boolean;
    /** 阻塞等待匹配的完整回复帧，等待期间可能派发反向调用。 */
    sendSync(clientId: number, data: Uint8Array): Uint8Array | null;
    /** 零分配复用缓冲同步收发：>0 为写入 replyBuf 的字节数，<0 表示溢出（立刻调用 takeSyncOverflow 取出），0 为失败 */
    sendSyncInto?(clientId: number, reqBuf: Uint8Array, reqLen: number, replyBuf: Uint8Array): number;
    /** 预注册可复用的同步收发缓冲区（成功返回 slotId >= 1；传 null 与 slotId 解除该实例注册） */
    registerSyncBuffers?(reqBuf: Uint8Array | null, replyBuf: Uint8Array | null, slotId?: number): number;
    /** 复用已注册的缓冲区，任务 ID 和协议版本必须与请求头一致。 */
    sendSyncFast?(clientId: number, reqLen: number, taskId: number, frameVersion: number, slotId: number): number;
    /** 散聚直写 + 仅载荷回写版极速同步发送，返回回复载荷字节数（< 0 表示失败） */
    sendRequestSyncFast?(
        clientId: number,
        slotId: number,
        taskId: number,
        flag: number,
        causalityLo: number,
        causalityHi: number,
        payload: Uint8Array,
        destPayload?: Uint8Array | null,
    ): number;
    /** 4 整数参数极速同步发送（小载荷直接写入预注册请求区 +16 偏移） */
    sendInlineSyncFast?(clientId: number, slotId: number, flag: number, payloadLen: number): number;
    /** 取出最近一次 sendSyncInto/sendSyncFast/sendRequestSyncFast 溢出时暂存的完整同步回复帧或载荷 */
    takeSyncOverflow?(): Uint8Array | null;
    /** 设置指定连接的关闭回调，传入 null 解除监听。 */
    onClose(clientId: number, callback: (() => void) | null): number;
    /** 设置入站二进制帧回调，传入 null 解除监听。 */
    onMsg(clientId: number, callback: ((data: Uint8Array) => void) | null): number;
    /** 监听共享内存加速通道打开/关闭状态变化（传 null 注销） */
    onFastChannelState?(callback: ((clientId: number, active: boolean) => void) | null): void;
    /** 从本地文件锁宿主表只读获取当前在线宿主列表 JSON 字符串 */
    runHostAppsString(): string;
}

/** 原生绑定加载入口。当前平台无可用预构建模块时返回 null。 */
export type NativeBindingLoader = () => INativeConnectionBinding | null;
