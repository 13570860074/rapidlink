/** 运行中的宿主应用信息 */
export interface IRunHostApp {
    hostPort: number;
    hostType: string;
    processId?: number;
    envelopeProtoVersion?: number;
    /** 宿主自定义元数据字节数组 */
    metadata?: Uint8Array;
}

/** 连接层交给任务层的握手结果，能力字段不传给业务回调。 */
export interface IConnectedHostApp extends IRunHostApp {
    syncFlag?: boolean;
}

/** 内部握手传递的客户端身份信息 */
export interface IClientHandshakeIdentity {
    metadata?: Uint8Array;
    processId?: number;
}

/** 建立通道连接时的可选配置（含客户端身份元数据与暴露前钩子） */
export interface IConnectChannelOptions {
    /** 可选：客户端自定义元数据（UTF-8 字符串或 Uint8Array，最大 256 KB） */
    metadata?: Uint8Array | string | null;
    /** 可选：正式暴露连接与触发 Open 前的初始化钩子；返回 false 或抛错则立即断开并判定连接失败 */
    onBeforeExpose?: (clientId: number, app: IRunHostApp) => boolean;
}

/** 查询在线宿主列表的可选配置项 */
export interface IRunHostAppsOptions {
    /**
     * 浏览器或无原生绑定环境下是否通过本机宿主同端口 HTTP 发现接口探测桌面原生宿主。
     * - 未注册本地 WASM 宿主时默认 true；
     * - 已注册本地 WASM 宿主时默认 false，可显式传 true 合并本机桌面宿主。
     */
    scanRemotePorts?: boolean;
    /**
     * 浏览器访问本机宿主 HTTP 发现接口的超时时间（毫秒，默认 350ms）。
     */
    httpTimeoutMs?: number;
}
