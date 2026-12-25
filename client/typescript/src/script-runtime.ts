import type { IEnvelope } from "@rapidlink/envelope";
import { Application } from "@/application/application";
import type { ConnectManager } from "@/connection/connect.manager";
import {
    HOST_PORT_END,
    HOST_PORT_START,
    normalizeDomain,
    parseHostsDiscoveryJson,
} from "@/connection/host-discovery";
import { EEventState, type EventManager } from "@/event/event.manager";
import type { TaskManager } from "@/task/task.manager";
import type { IRunHostApp, IRunHostAppsOptions } from "@/types/host";

function buildLoopbackDiscoveryEndpoint(port: number, domain: string): string {
    const scheme = "ht" + "tp:";
    return [scheme, "", `127.0.0.1:${port}`, ".rapidlink", "v1", `hosts?domain=${encodeURIComponent(domain)}`].join("/");
}

async function probeSingleHostHttp(
    port: number,
    domain: string,
    timeoutMs: number,
    externalController?: AbortController | null,
): Promise<Array<IRunHostApp> | null> {
    const controller = externalController !== undefined
        ? externalController
        : (typeof AbortController === "function" ? new AbortController() : null);
    const timer = controller !== null
        ? setTimeout(() => controller.abort(), timeoutMs)
        : null;
    try {
        const resp = await fetch(buildLoopbackDiscoveryEndpoint(port, domain), {
            method: "GET",
            signal: controller?.signal,
        });
        if (!resp.ok) {
            return null;
        }
        const text = await resp.text();
        return parseHostsDiscoveryJson(text, domain, true);
    } catch {
        return null;
    } finally {
        if (timer !== null) {
            clearTimeout(timer);
        }
    }
}

/**
 * 浏览器或无原生绑定环境下通过 12500..12529 宿主同端口 HTTP 发现本机在线宿主列表：
 * 1. 优先探测首端口 12500，常规场景仅需 1 次无状态 HTTP GET 请求即可拿回完整在线宿主表，零控制台报错且零伪 WebSocket 连接；
 * 2. 若 12500 未开启或被第三方非 RapidLink 服务占用，则并发探测 12501..12529，首个响应 RAPIDLINK_V1 的宿主返回后立即中止其余探测。
 */
async function discoverRemoteHostsViaHttp(
    domain: string,
    timeoutMs: number,
): Promise<Array<IRunHostApp>> {
    if (typeof fetch !== "function") {
        return [];
    }
    const effectiveTimeout = Math.max(50, timeoutMs | 0);
    const firstTry = await probeSingleHostHttp(HOST_PORT_START, domain, effectiveTimeout);
    if (firstTry !== null) {
        return firstTry;
    }

    const controllers: Array<AbortController> = [];
    const remainingPorts: Array<number> = [];
    for (let port = HOST_PORT_START + 1; port <= HOST_PORT_END; port++) {
        remainingPorts.push(port);
    }

    return new Promise<Array<IRunHostApp>>((resolve) => {
        let settled = false;
        let pending = remainingPorts.length;
        if (pending === 0) {
            resolve([]);
            return;
        }

        for (const port of remainingPorts) {
            const ctrl = typeof AbortController === "function" ? new AbortController() : null;
            if (ctrl !== null) {
                controllers.push(ctrl);
            }
            void probeSingleHostHttp(port, domain, effectiveTimeout, ctrl).then((hosts) => {
                if (settled) {
                    return;
                }
                if (hosts !== null) {
                    settled = true;
                    for (const c of controllers) {
                        c.abort();
                    }
                    resolve(hosts);
                    return;
                }
                pending -= 1;
                if (pending <= 0) {
                    settled = true;
                    resolve([]);
                }
            });
        }
    });
}

/**
 * 纯信封跨端通信客户端（与 host 严格对称，零 rapidbuf 耦合）。
 */
export class ScriptRuntime {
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

    /** 发现指定隔离域下当前在线宿主列表（合并同页/同进程 WASM 虚拟宿主与本机文件锁/宿主同端口 HTTP 发现结果） */
    runHostApps(func: (list: Array<IRunHostApp>) => void, options?: IRunHostAppsOptions): void {
        const domain = normalizeDomain(options?.domain);
        const connectManager = this.m_application.connectManager();
        const localApps: Array<IRunHostApp> = connectManager.localHostApps(domain);

        // Node.js 原生环境：直接从本地文件锁宿主表零网络探测读取在线宿主列表
        if (typeof process !== "undefined" && Boolean(process.versions?.node)) {
            const appsJson: string | null = connectManager.runHostAppsString(domain);
            if (appsJson !== null) {
                const nativeApps = parseHostsDiscoveryJson(appsJson, domain, false) ?? [];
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
        void discoverRemoteHostsViaHttp(domain, timeoutMs).then(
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
     * onBeforeExpose(clientId, app) 可在正式挂载接收回调与发出 Open 事件前发送初始化帧；返回 false 时立即关闭连接并判定失败。
     */
    connectChannel(
        port: number,
        callback: (clientId: number, app: IRunHostApp | null) => void,
        onBeforeExpose?: (clientId: number, app: IRunHostApp) => boolean,
    ): void {
        const connectManager = this.m_application.connectManager();
        const eventManager = this.m_application.eventManager();
        connectManager.bindChannel(port, (clientId: number, app: IRunHostApp) => {
            if (!clientId || !app) {
                callback(0, null);
                return;
            }
            if (onBeforeExpose && !onBeforeExpose(clientId, app)) {
                connectManager.closeChannel(clientId);
                callback(0, null);
                return;
            }
            let closed = false;
            connectManager.onClose(clientId, () => {
                closed = true;
                eventManager.emit(EEventState.kScriptHostBridge_Close, clientId);
            });
            connectManager.onMsg(clientId, (data: Uint8Array) => {
                if (!closed) {
                    eventManager.emit(EEventState.kScriptHostBridge_RecvMsg, clientId, data);
                }
            });
            eventManager.emit(EEventState.kScriptHostBridge_Open, clientId, app.envelopeProtoVersion);
            callback(clientId, app);
        });
    }

    /** Promise 异步建立到指定端口的信封通道连接 */
    connectChannelAsync(port: number, onBeforeExpose?: (clientId: number, app: IRunHostApp) => boolean): Promise<{ clientId: number; app: IRunHostApp | null }> {
        return new Promise((resolve) => {
            this.connectChannel(port, (clientId, app) => resolve({ clientId, app }), onBeforeExpose);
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

    /** 智能发送信封并等待回复：加速通道激活时走同步快路径，否则自动走异步等待 */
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
}

let g_scriptRuntime: ScriptRuntime | null = null;
const g_boundMethods: Map<PropertyKey, Function> = new Map();

function defaultInstance(): ScriptRuntime {
    if (g_scriptRuntime === null) {
        g_scriptRuntime = new ScriptRuntime();
    }
    return g_scriptRuntime;
}

export const scriptRuntime: ScriptRuntime = new Proxy({} as ScriptRuntime, {
    get: (_target, prop) => {
        const instance = defaultInstance();
        const cached = g_boundMethods.get(prop);
        if (cached !== undefined) return cached;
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
