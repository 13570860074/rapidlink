/** 原生连接通道协商后返回的宿主运行信息 */
export interface INativeRunHostApp {
    hostPort: number;
    hostType: string;
    processId: number;
    envelopeProtoVersion: number;
    hostData?: Uint8Array;
}

/**
 * 原生连接绑定（对应 ConnectManager 的宿主通道接口）。
 * 连接事件由 native 主线程调度器驱动，业务层不直接接触线程和事件泵。
 */
export interface INativeConnectionBinding {
    init(): void;
    destroy(): void;

    /** 正式连接自动完成传输升级；probe=true 仅探测 WebSocket，不启用共享内存。 */
    bindChannel(port: number, callback: (clientId: number, app: INativeRunHostApp | null) => void, probe?: boolean): void;
    closeChannel(clientId: number): void;
    sendMsg(clientId: number, data: Uint8Array): boolean;
    sendSync(clientId: number, data: Uint8Array): Uint8Array | null;
    /** 零分配复用缓冲同步收发：>0 为写入 replyBuf 的字节数，<0 表示溢出（立刻调用 takeSyncOverflow 取出），0 为失败 */
    sendSyncInto?(clientId: number, reqBuf: Uint8Array, reqLen: number, replyBuf: Uint8Array): number;
    /** 预注册可复用的同步收发缓冲区（仅需初始化时调用一次，传 null 解除注册） */
    registerSyncBuffers?(reqBuf: Uint8Array | null, replyBuf: Uint8Array | null): boolean;
    /** 极速复用缓冲同步收发（直接使用已注册缓冲并跳过 C++ 侧信封头重复解码） */
    sendSyncFast?(clientId: number, reqLen: number, taskId: number, frameVersion: number): number;
    /** 取出最近一次 sendSyncInto/sendSyncFast 溢出时暂存的完整回复帧 */
    takeSyncOverflow?(): Uint8Array | null;
    onClose(clientId: number, callback: (() => void) | null): number;
    onMsg(clientId: number, callback: ((data: Uint8Array) => void) | null): number;
    /** 监听共享内存加速通道打开/关闭状态变化（传 null 注销） */
    onFastChannelState?(callback: ((clientId: number, active: boolean) => void) | null): void;
    /** 从本地文件锁宿主表只读获取当前在线宿主列表 JSON 字符串 */
    runHostAppsString(): string;
}

export type NativeBindingLoader = () => INativeConnectionBinding;
