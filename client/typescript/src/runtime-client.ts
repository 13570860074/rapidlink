import {
    cancelMessage, eventMessage, replyMessage, streamMessage, subscriptionMessage, taskMessage,
} from "@/task/task-messages";
import type { ReplyCallback } from "@/task/task-replies";
import type {
    IRuntimeEnvelope, IRuntimeSendOptions, IRuntimeWaitOptions,
    IRuntimeTaskOptions, IRuntimeAsyncTaskOptions, IRuntimeStreamOptions,
    IRuntimeSubscriptionOptions, IRuntimeEventOptions, IRuntimeReplyOptions, IRuntimeCancelOptions,
    RuntimeAsyncCallback,
} from "@/types/message";
import { Application } from "@/application/application";
import type { ConnectManager } from "@/connection/connect.manager";
import {
    discoverRemoteHostsViaHttp,
    coerceMetadataBytes,
    parseHostsDiscoveryJson,
} from "@/connection/host-discovery";
import { EEventState, type EventManager } from "@/event/event.manager";
import { MAX_CONTROL_METADATA_BYTES } from "@/task/task";
import { requestAsync, type TaskManager } from "@/task/task.manager";
import type {
    IClientHandshakeIdentity,
    IConnectChannelOptions,
    IRunHostApp,
    IRunHostAppsOptions,
} from "@/types/host";

/**
 * 客户端运行时，负责宿主发现、消息收发和回调重入。
 */
export class RuntimeClient {
    private readonly m_application: Application;

    /** 省略 app 时新建独立的连接、任务和监听状态。传入同一个 app 的实例共享这些状态。 */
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

    /** 关闭全部连接，尚未交付的专属回复回调以 null 结算。已排队的 Promise 续体仍可执行。 */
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
     * 连接成功时先触发 onOpen，再回传连接信息。握手失败、钩子拒绝或回调期间关闭均返回 (0, null)。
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
        connectManager.bindChannel(port, (clientId, connected) => {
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

    /** 等待连接结果。失败时 clientId 为 0，app 为 null。 */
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

    /** 单向任务。返回非零任务 ID，提交失败返回 0。 */
    task(options: IRuntimeTaskOptions): number {
        return this.send(options.clientId, taskMessage(options));
    }

    /** 在当前线程等待宿主回复。取消或调用失败返回 null，业务错误由回复的 Error 位表示。 */
    taskSync(options: IRuntimeTaskOptions): IRuntimeEnvelope | null {
        return this.sendSync(options.clientId, taskMessage(options));
    }

    /** 提交任务并等待回复。可通过 onTaskId 提前获取取消所需的 ID。 */
    taskAsync(options: IRuntimeAsyncTaskOptions): Promise<IRuntimeEnvelope | null>;
    taskAsync(options: IRuntimeAsyncTaskOptions, callback: RuntimeAsyncCallback): boolean;
    taskAsync(options: IRuntimeAsyncTaskOptions, callback?: RuntimeAsyncCallback) {
        return requestAsync(this.taskManager(), options.clientId, taskMessage(options), callback, options.onTaskId);
    }

    /** 单向发送流帧。Open 可省略 taskId，成功返回供后续帧复用的流 ID，失败返回 0。 */
    stream(options: IRuntimeStreamOptions): number {
        const message = streamMessage(options);
        return message ? this.send(options.clientId, message) : 0;
    }

    /** 同步等待当前帧的回复。打开流时用回复的 id 发送后续帧。 */
    streamSync(options: IRuntimeStreamOptions): IRuntimeEnvelope | null {
        const message = streamMessage(options);
        return message ? this.sendSync(options.clientId, message) : null;
    }

    /** 异步等待当前帧的回复。同一条流的并发帧按 seq 分别匹配。 */
    streamAsync(options: IRuntimeStreamOptions): Promise<IRuntimeEnvelope | null>;
    streamAsync(options: IRuntimeStreamOptions, callback: RuntimeAsyncCallback): boolean;
    streamAsync(options: IRuntimeStreamOptions, callback?: RuntimeAsyncCallback) {
        return requestAsync(this.taskManager(), options.clientId, streamMessage(options), callback);
    }

    /** 在宿主登记订阅或更新已有订阅，返回事件 ID，提交失败返回 0。请另用 onEvent 监听宿主推送。 */
    subscribe(options: IRuntimeSubscriptionOptions): number {
        return this.send(options.clientId, subscriptionMessage(options));
    }

    /** 向宿主发送退订通知。返回值表示是否提交成功，本地 onEvent 监听由 off 移除。 */
    unsubscribe(options: IRuntimeEventOptions): boolean {
        return this.send(options.clientId, eventMessage(options, true)) !== 0;
    }

    /** 单向触发宿主的 onEvent，沿用 eventId，不改变订阅。返回值只表示是否提交成功。 */
    event(options: IRuntimeEventOptions): boolean {
        return this.send(options.clientId, eventMessage(options)) !== 0;
    }

    /** 向宿主触发一次事件，同步等待本次触发的回复。取消或调用失败返回 null。 */
    eventSync(options: IRuntimeEventOptions): IRuntimeEnvelope | null {
        return this.sendSync(options.clientId, eventMessage(options));
    }

    /** 向宿主触发一次事件，异步等待对应 eventId 和 seq 的回复。 */
    eventAsync(options: IRuntimeEventOptions): Promise<IRuntimeEnvelope | null>;
    eventAsync(options: IRuntimeEventOptions, callback: RuntimeAsyncCallback): boolean;
    eventAsync(options: IRuntimeEventOptions, callback?: RuntimeAsyncCallback) {
        return requestAsync(this.taskManager(), options.clientId, eventMessage(options), callback);
    }

    /** 回复宿主请求。taskId 取收到的 id，流和事件还要传回原 seq。重复回复返回 false。 */
    reply(options: IRuntimeReplyOptions): boolean {
        return this.send(options.clientId, replyMessage(options)) !== 0;
    }

    /** 将本次调用标为业务错误。与 reply 共用一次回复机会，payload 可携带错误说明。 */
    replyError(options: IRuntimeReplyOptions): boolean {
        return this.send(options.clientId, replyMessage(options, true)) !== 0;
    }

    /** 向宿主发送取消通知并清理本地等待。指定非零 seq 只取消对应帧。 */
    cancel(options: IRuntimeCancelOptions): boolean {
        return this.send(options.clientId, cancelMessage(options)) !== 0;
    }

    /** 发送一帧，成功返回非零 ID，失败返回 0。回复或取消使用此重载。 */
    send(clientId: number, envelope: IRuntimeSendOptions): number;
    send(clientId: number, envelope: IRuntimeWaitOptions, callback?: ReplyCallback): number;
    send(clientId: number, envelope: IRuntimeSendOptions, callback?: ReplyCallback): number {
        return this.m_application.taskManager().send(clientId, envelope, callback);
    }

    /** 异步发送一帧信封并等待匹配 RESPONSE */
    sendAsync(clientId: number, envelope: IRuntimeWaitOptions): Promise<IRuntimeEnvelope | null> {
        return this.m_application.taskManager().sendAsync(clientId, envelope);
    }

    /** 等待匹配的回复，同一调用链的反调可能在本方法返回前进入业务监听器。 */
    sendSync(clientId: number, envelope: IRuntimeWaitOptions): IRuntimeEnvelope | null {
        return this.m_application.taskManager().sendSync(clientId, envelope);
    }

    /** 同步发送普通请求。返回的字节视图可能在下一次同步调用时被覆盖，需保留时请立即复制。错误回复会抛出异常。 */
    sendRequestSync(clientId: number, flag: number, payload: Uint8Array): Uint8Array | null {
        return this.m_application.taskManager().sendRequestSync(clientId, flag, payload);
    }

    /** 按通道策略选择等待方式。返回值始终是 Promise，选中同步路径时会先阻塞再返回。 */
    sendAuto(clientId: number, envelope: IRuntimeWaitOptions): Promise<IRuntimeEnvelope | null> {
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
    onTask(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_application.taskManager().onTask(func);
    }

    /** 监听宿主发来的流消息帧（STREAM） */
    onStream(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_application.taskManager().onStream(func);
    }

    /** 监听宿主发来的事件。返回本地监听 ID，供 off 使用。订阅 ID 由 subscribe 返回。 */
    onEvent(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_application.taskManager().onEvent(func);
    }

    /** 监听未被等待表消费的取消帧（CANCEL） */
    onCancel(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_application.taskManager().onCancel(func);
    }

    /** 监听未被等待表消费的兜底回复帧（RESPONSE） */
    onReply(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_application.taskManager().onReply(func);
    }

    /** 按监听 ID 注销通过 onOpen..onReply 注册的事件监听 */
    off(listenerId: number): boolean {
        return this.m_application.taskManager().off(listenerId);
    }
}

let g_runtimeClient: RuntimeClient | null = null;
const g_boundMethods: Map<PropertyKey, Function> = new Map();

/** 首次使用时才创建默认实例，避免仅导入 SDK 就初始化应用容器。 */
function defaultInstance(): RuntimeClient {
    if (g_runtimeClient === null) {
        g_runtimeClient = new RuntimeClient();
    }
    return g_runtimeClient;
}

/** 默认客户端。按属性缓存绑定后的方法，解构调用时仍能访问同一实例。 */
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
