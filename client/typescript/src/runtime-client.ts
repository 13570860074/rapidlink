import type { IEnvelope } from "@rapidlink/envelope";
import { Application } from "@/application/application";
import type { ConnectManager } from "@/connection/connect.manager";
import {
    discoverRemoteHostsViaHttp,
    coerceMetadataBytes,
    parseHostsDiscoveryJson,
} from "@/connection/host-discovery";
import { EEventState, type EventManager } from "@/event/event.manager";
import { MAX_CONTROL_METADATA_BYTES } from "@/task/task";
import type { TaskManager } from "@/task/task.manager";
import type {
    IClientHandshakeIdentity,
    IConnectedHostApp,
    IConnectChannelOptions,
    IRunHostApp,
    IRunHostAppsOptions,
} from "@/types/host";

/**
 * 客户端运行时，负责宿主发现、消息收发和回调重入。
 */
export class RuntimeClient {
    private readonly m_application: Application;

    constructor(app?: Application) {
        this.m_application = app ?? new Application();
    }

    /** 获取底层应用容器实例 */
    application(): Application {
        return this.m_application;
    }

    /** 获取连接管理器 */
    connectManager(): ConnectManager {
        return this.m_application.connectManager();
    }

    /** 获取任务调度管理器 */
    taskManager(): TaskManager {
        return this.m_application.taskManager();
    }

    /** 获取内部事件管理器 */
    eventManager(): EventManager {
        return this.m_application.eventManager();
    }

    /** 初始化全部底层管理器与传输层 */
    async init(): Promise<void> {
        await this.m_application.load();
    }

    /** 销毁客户端运行时并关闭全部活跃连接 */
    destroy(): void {
        this.m_application.destroy();
    }

    /** 发现当前在线宿主列表（合并同页/同进程 WASM 虚拟宿主与本机文件锁/宿主同端口 HTTP 发现结果） */
    runHostApps(func: (list: Array<IRunHostApp>) => void, options?: IRunHostAppsOptions): void {
        const connectManager = this.m_application.connectManager();
        const localApps: Array<IRunHostApp> = connectManager.localHostApps();

        // Node.js 原生环境：直接从本地文件锁宿主表零网络探测读取在线宿主列表
        if (typeof process !== "undefined" && Boolean(process.versions?.node)) {
            const appsJson: string | null = connectManager.readHostRegistryJson();
            if (appsJson !== null) {
                const nativeApps = parseHostsDiscoveryJson(appsJson, false) ?? [];
                func([...localApps, ...nativeApps]);
                return;
            }
        }

        const shouldScanRemote = options?.scanRemotePorts ?? (localApps.length === 0);
        if (!shouldScanRemote) {
            func([...localApps]);
            return;
        }

        // 浏览器或无原生扩展环境：通过 12500..12529 宿主同端口 HTTP 发现接口获取在线宿主表
        const timeoutMs = options?.httpTimeoutMs ?? 350;
        void discoverRemoteHostsViaHttp(timeoutMs).then(
            (remoteApps) => func([...localApps, ...remoteApps]),
            () => func([...localApps]),
        );
    }

    /** Promise 异步发现当前在线宿主列表 */
    runHostAppsAsync(options?: IRunHostAppsOptions): Promise<Array<IRunHostApp>> {
        return new Promise((resolve) => {
            this.runHostApps(resolve, options);
        });
    }

    /**
     * 建立到指定端口的信封通道连接。
     * 第三参数可传连接配置对象（含 metadata / onBeforeExpose）或直接传 onBeforeExpose 函数。
     */
    connectChannel(
        port: number,
        callback: (clientId: number, app: IRunHostApp | null) => void,
        optionsOrBeforeExpose?: IConnectChannelOptions | ((clientId: number, app: IRunHostApp) => boolean),
    ): void {
        const opts: IConnectChannelOptions = typeof optionsOrBeforeExpose === "function"
            ? { onBeforeExpose: optionsOrBeforeExpose }
            : (optionsOrBeforeExpose ?? {});
        const metadata = opts.metadata !== undefined && opts.metadata !== null
            ? coerceMetadataBytes(opts.metadata)
            : undefined;
        if (metadata !== undefined && metadata.byteLength > MAX_CONTROL_METADATA_BYTES) {
            callback(0, null);
            return;
        }
        const identity: IClientHandshakeIdentity | undefined = metadata === undefined ? undefined : { metadata };
        const onBeforeExpose = opts.onBeforeExpose;

        const connectManager = this.m_application.connectManager();
        const eventManager = this.m_application.eventManager();
        connectManager.bindChannel(port, (clientId: number, connected: IConnectedHostApp) => {
            if (!clientId || !connected) {
                callback(0, null);
                return;
            }
            // 钩子可以发起初始化请求，也可以关闭通道或销毁 Runtime。
            let closed = false;
            let exposed = false;
            const { syncFlag, ...app } = connected;
            this.taskManager().prepareClient(clientId, app.envelopeProtoVersion, syncFlag === true);
            connectManager.onClose(clientId, () => {
                closed = true;
                eventManager.emit(EEventState.kScriptHostBridge_Close, clientId, exposed);
            });
            connectManager.onMsg(clientId, (data: Uint8Array) => {
                if (!closed) {
                    eventManager.emit(EEventState.kScriptHostBridge_RecvMsg, clientId, data);
                }
            });
            if (!closed && onBeforeExpose) {
                let accepted = false;
                try {
                    accepted = onBeforeExpose(clientId, app);
                } catch {
                    // 初始化钩子抛错与明确拒绝使用相同的失败路径。
                }
                if (!accepted && !closed) {
                    connectManager.closeChannel(clientId);
                }
            }
            if (!closed) {
                exposed = true;
                eventManager.emit(EEventState.kScriptHostBridge_Open, clientId, app.envelopeProtoVersion);
            }
            if (closed) {
                callback(0, null);
                return;
            }
            callback(clientId, app);
        }, false, identity);
    }

    /** Promise 异步建立到指定端口的信封通道连接 */
    connectChannelAsync(port: number, optionsOrBeforeExpose?: IConnectChannelOptions | ((clientId: number, app: IRunHostApp) => boolean)): Promise<{ clientId: number; app: IRunHostApp | null }> {
        return new Promise((resolve) => {
            this.connectChannel(port, (clientId, app) => resolve({ clientId, app }), optionsOrBeforeExpose);
        });
    }

    /** 关闭指定客户端连接通道 */
    closeChannel(clientId: number): void {
        this.m_application.connectManager().closeChannel(clientId);
    }

    /** 增加指定通道的事件循环保活引用计数 */
    refChannel(clientId: number): void {
        this.m_application.connectManager().refChannel(clientId);
    }

    /** 减少指定通道的事件循环保活引用计数 */
    unrefChannel(clientId: number): void {
        this.m_application.connectManager().unrefChannel(clientId);
    }

    /** 查询指定连接是否已启用共享内存/SAB 加速通道 */
    isFastChannel(clientId: number): boolean {
        return this.m_application.connectManager().isFastChannel(clientId);
    }

    /** 查询当前连接是否支持显式同步发送，独立于 sendAuto 的选择策略。 */
    supportsSync(clientId: number): boolean {
        return this.m_application.connectManager().supportsSync(clientId);
    }

    /** 查询当前线程是否正处于同步阻塞请求等待栈中 */
    isWaitingSync(): boolean {
        return this.m_application.taskManager().isWaitingSync();
    }

    /** 分配下一个奇数任务/流 ID */
    nextId(): number {
        return this.m_application.taskManager().nextId();
    }

    /** 发送一帧信封（可选注册单次回复回调），成功返回非零 ID */
    send(clientId: number, envelope: IEnvelope, callback?: (envelope: Required<IEnvelope> | null) => void): number {
        return this.m_application.taskManager().send(clientId, envelope, callback);
    }

    /** 异步发送一帧信封并等待匹配 RESPONSE */
    sendAsync(clientId: number, envelope: IEnvelope): Promise<Required<IEnvelope> | null> {
        return this.m_application.taskManager().sendAsync(clientId, envelope);
    }

    /** 同步阻塞发送一帧信封并等待匹配 RESPONSE */
    sendSync(clientId: number, envelope: IEnvelope): Required<IEnvelope> | null {
        return this.m_application.taskManager().sendSync(clientId, envelope);
    }

    /** 零对象分配热路径：同步发送 REQUEST 并返回回复载荷的借用视图 */
    sendRequestSync(clientId: number, flag: number, payload: Uint8Array): Uint8Array | null {
        return this.m_application.taskManager().sendRequestSync(clientId, flag, payload);
    }

    /** 按当前通道的同步能力与自动调用策略选择同步或异步等待。 */
    sendAuto(clientId: number, envelope: IEnvelope): Promise<Required<IEnvelope> | null> {
        return this.m_application.taskManager().sendAuto(clientId, envelope);
    }

    /** 监听通道连接建立 */
    onOpen(func: (clientId: number) => void): number {
        return this.m_application.taskManager().onOpen(func);
    }

    /** 监听通道连接断开 */
    onClose(func: (clientId: number) => void): number {
        return this.m_application.taskManager().onClose(func);
    }

    /** 监听宿主发来的普通请求帧（REQUEST） */
    onTask(func: (clientId: number, envelope: Required<IEnvelope>) => void): number {
        return this.m_application.taskManager().onTask(func);
    }

    /** 监听宿主发来的流消息帧（STREAM） */
    onStream(func: (clientId: number, envelope: Required<IEnvelope>) => void): number {
        return this.m_application.taskManager().onStream(func);
    }

    /** 监听宿主推送的事件帧（EVENT） */
    onEvent(func: (clientId: number, envelope: Required<IEnvelope>) => void): number {
        return this.m_application.taskManager().onEvent(func);
    }

    /** 监听未被等待表消费的取消帧（CANCEL） */
    onCancel(func: (clientId: number, envelope: Required<IEnvelope>) => void): number {
        return this.m_application.taskManager().onCancel(func);
    }

    /** 监听未被等待表消费的兜底回复帧（RESPONSE） */
    onReply(func: (clientId: number, envelope: Required<IEnvelope>) => void): number {
        return this.m_application.taskManager().onReply(func);
    }

    /** 按监听 ID 注销通过 onOpen..onReply 注册的事件监听 */
    off(listenerId: number): boolean {
        return this.m_application.taskManager().off(listenerId);
    }
}

let g_runtimeClient: RuntimeClient | null = null;
const g_boundMethods: Map<PropertyKey, Function> = new Map();

function defaultInstance(): RuntimeClient {
    if (g_runtimeClient === null) {
        g_runtimeClient = new RuntimeClient();
    }
    return g_runtimeClient;
}

export const runtimeClient: RuntimeClient = new Proxy({} as RuntimeClient, {
    get: (_target, prop) => {
        const instance = defaultInstance();
        const cached = g_boundMethods.get(prop);
        if (cached !== undefined) {
            return cached;
        }
        const value = Reflect.get(instance, prop);
        if (typeof value === "function") {
            const bound = value.bind(instance);
            g_boundMethods.set(prop, bound);
            return bound;
        }
        return value;
    },
    set: (_target, prop, value) => {
        g_boundMethods.delete(prop);
        return Reflect.set(defaultInstance(), prop, value);
    },
});
