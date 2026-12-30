import { loadNativeRuntimeBinding } from "./native-binding.js";
import { RuntimeEnvelopeCtrl, RuntimeStreamType } from "./types.js";
import type {
    INativeRuntimeBinding,
    IRuntimeCallbacks,
    IRuntimeCancelOptions,
    IRuntimeClientInfo,
    IRuntimeEnvelope,
    IRuntimeEventItem,
    IRuntimeEventOptions,
    IRuntimeHostInfo,
    IRuntimeInitOptions,
    IRuntimeReplyOptions,
    IRuntimeStreamOptions,
    IRuntimeTaskOptions,
    IRuntimeAsyncTaskOptions,
    RuntimeAsyncCallback,
} from "./types.js";

type MessageListener = (clientId: number, envelope: IRuntimeEnvelope) => void;
type ClientListener = (clientId: number) => void;

/** 保存一次批量注册的监听及所属包装实例，整组监听共用一个 ID。 */
interface FListenerRecord {
    readonly id: number;
    readonly owner: RuntimeHost;
    readonly callbacks: IRuntimeCallbacks;
}

/**
 * 进程级原生回调共享分发中心：
 * 底层 C++ Runtime 与 N-API Addon 为单进程（单 napi_env）单例，通过统一监听表转发，
 * 避免不同包装实例互相覆盖原生回调。所有者销毁时才清空全局监听。
 */
// 只有成功初始化的包装实例拥有销毁权。其他实例仍可独立注册和移除监听。
let g_owner: RuntimeHost | null = null;
let g_sharedBinding: INativeRuntimeBinding | null = null;
let g_nextGlobalListenerId = 1;
const g_globalListeners = new Map<number, FListenerRecord>();
const g_textEncoder = new TextEncoder();

/** 同时识别原生 Promise 和实现 then 的返回值，以便接收监听器的异步异常。 */
function isPromiseLike(value: unknown): value is PromiseLike<unknown> {
    return (
        value !== null &&
        (typeof value === "object" || typeof value === "function") &&
        typeof (value as PromiseLike<unknown>).then === "function"
    );
}

/** 监听器异常时尝试发送一次错误回复。原生层会拒绝已回复或已取消的帧。 */
function sendAutoReplyError(clientId: number, envelope: IRuntimeEnvelope, error: unknown): void {
    const text = error instanceof Error ? (error.stack || error.message) : String(error);
    const errBytes = g_textEncoder.encode(text);
    try {
        g_sharedBinding?.replyError(clientId, envelope.id, errBytes, envelope.seq);
    } catch {
        // 自动错误回包失败不再二次抛出
    }
}

/** 按注册快照通知连接变化，监听器在回调中增删注册不会改变本轮遍历。 */
function dispatchClientEvent(select: (cbs: IRuntimeCallbacks) => ClientListener | undefined, clientId: number): void {
    if (g_globalListeners.size === 0) {
        return;
    }
    const snapshot = Array.from(g_globalListeners.values());
    for (const entry of snapshot) {
        const fn = select(entry.callbacks);
        if (fn !== undefined) {
            try {
                const ret: unknown = fn(clientId);
                if (isPromiseLike(ret)) {
                    ret.then(undefined, () => {
                        // 隔离异步监听器异常
                    });
                }
            } catch {
                // 单个业务监听器抛错不影响其余监听器与主循环
            }
        }
    }
}

/** 派发同一消息给本轮监听器，收集异常后只为要求回复的业务帧尝试回错。 */
function dispatchEnvelopeEvent(
    select: (cbs: IRuntimeCallbacks) => MessageListener | undefined,
    clientId: number,
    envelope: IRuntimeEnvelope,
    autoReplyError: boolean = false,
): void {
    const shouldReplyError = autoReplyError && (envelope.ctrl & RuntimeEnvelopeCtrl.ExpectReply) !== 0 && envelope.id !== 0;
    let handlerCount = 0;
    let hasError = false;
    let firstError: unknown;
    const pendingPromises: Array<PromiseLike<unknown>> = [];
    const snapshot = g_globalListeners.size > 0 ? Array.from(g_globalListeners.values()) : [];
    for (const entry of snapshot) {
        const fn = select(entry.callbacks);
        if (fn !== undefined) {
            handlerCount++;
            try {
                const ret: unknown = fn(clientId, envelope);
                if (isPromiseLike(ret)) {
                    pendingPromises.push(ret);
                }
            } catch (error) {
                if (!hasError) {
                    hasError = true;
                    firstError = error;
                }
            }
        }
    }
    if (shouldReplyError && handlerCount === 0) {
        sendAutoReplyError(clientId, envelope, new Error("No handler registered"));
        return;
    }
    if (shouldReplyError && hasError) {
        sendAutoReplyError(clientId, envelope, firstError);
        for (const p of pendingPromises) {
            p.then(undefined, () => { });
        }
        return;
    }
    // 同步重入期间不能等待 Promise 续体。已当场回复时，原生层会拒绝下面的重复回包。
    if (shouldReplyError && g_sharedBinding?.isInSyncWait() === true) {
        for (const p of pendingPromises) {
            p.then(undefined, () => { });
        }
        sendAutoReplyError(
            clientId,
            envelope,
            new Error(
                pendingPromises.length > 0
                    ? "Async handler is not supported during synchronous reentrant wait; reply synchronously"
                    : "Deferred reply is not supported during synchronous reentrant wait; reply synchronously",
            ),
        );
        return;
    }
    for (const p of pendingPromises) {
        p.then(undefined, (err) => {
            if (shouldReplyError) {
                sendAutoReplyError(clientId, envelope, err);
            }
        });
    }
}

/** 只安装一组原生回调，后续 RuntimeHost 实例复用同一分发入口。 */
function ensureSharedBinding(): INativeRuntimeBinding {
    if (g_sharedBinding !== null) {
        return g_sharedBinding;
    }
    const binding = loadNativeRuntimeBinding();
    binding.onOpen((clientId) => dispatchClientEvent((c) => c.onOpen, clientId));
    binding.onClose((clientId) => dispatchClientEvent((c) => c.onClose, clientId));
    binding.onTask((clientId, env) => dispatchEnvelopeEvent((c) => c.onTask, clientId, env, true));
    binding.onStream((clientId, env) => dispatchEnvelopeEvent((c) => c.onStream, clientId, env, true));
    binding.onEvent((clientId, env) => dispatchEnvelopeEvent((c) => c.onEvent, clientId, env, true));
    binding.onCancel((clientId, env) => dispatchEnvelopeEvent((c) => c.onCancel, clientId, env));
    binding.onReply((clientId, env) => dispatchEnvelopeEvent((c) => c.onReply, clientId, env));
    g_sharedBinding = binding;
    return binding;
}

/**
 * Node.js / Electron 侧 RapidLink 宿主服务端运行时封装。
 * 与 C / C++ (`rapidlink::RuntimeHost`) / C# (`RuntimeHost`) / Python (`RuntimeHost`) 共享一致心智模型。
 */
export class RuntimeHost {
    private ensureBinding(): INativeRuntimeBinding {
        return ensureSharedBinding();
    }

    /** Runtime ABI 版本 */
    abiVersion(): number {
        return this.ensureBinding().abiVersion();
    }

    /** Envelope 协议版本 */
    envelopeVersion(): number {
        return this.ensureBinding().envelopeVersion();
    }

    /** 查询当前主线程是否正在执行 taskSync / streamSync / eventSync 同步阻塞等待 */
    isInSyncWait(): boolean {
        return this.ensureBinding().isInSyncWait();
    }

    /** 查询当前宿主的运行信息快照（未启动时返回 null） */
    hostInfo(): IRuntimeHostInfo | null {
        return this.ensureBinding().hostInfo();
    }

    /** 枚举本机所有存活宿主记录（支持宿主间相互发现） */
    listHosts(): Array<IRuntimeHostInfo> {
        return this.ensureBinding().listHosts();
    }

    /** 查询指定客户端身份快照（onOpen 与 onClose 回调内均有效） */
    clientInfo(clientId: number): IRuntimeClientInfo | null {
        return this.ensureBinding().clientInfo(clientId);
    }

    /** 枚举当前所有在线已握手客户端身份列表 */
    listClients(): Array<IRuntimeClientInfo> {
        return this.ensureBinding().listClients();
    }

    /** 主动断开指定客户端连接并触发内部清理与 onClose 通知 */
    closeClient(clientId: number): boolean {
        return this.ensureBinding().closeClient(clientId);
    }

    /** 启动宿主服务端 */
    init(options?: IRuntimeInitOptions | null): boolean {
        if (g_owner !== null && g_owner !== this) {
            return false;
        }
        if (!this.ensureBinding().init(options ?? null)) {
            return false;
        }
        g_owner = this;
        return true;
    }

    /** 所有者结束整个宿主会话，其他实例只解除自身监听。 */
    destroy(): void {
        if (g_owner !== this) {
            for (const [id, listener] of g_globalListeners) {
                if (listener.owner === this) {
                    g_globalListeners.delete(id);
                }
            }
            return;
        }
        g_globalListeners.clear();
        g_sharedBinding?.destroy();
        g_owner = null;
    }

    /* ============================== Task（普通请求） ============================== */

    /** 向指定客户端发送普通请求（不等待回复），成功返回非零任务 ID */
    task(options: IRuntimeTaskOptions): number {
        return this.ensureBinding().task(options.clientId, options.flag, options.payload ?? null);
    }

    /** 向指定客户端异步发送普通请求并等待回复（Promise 模式：失败、取消或断连时解析为 null） */
    taskAsync(options: IRuntimeAsyncTaskOptions): Promise<IRuntimeEnvelope | null>;
    /** 回调模式返回是否提交成功。成功后可从 onTaskId 获取本次任务的 ID。 */
    taskAsync(options: IRuntimeAsyncTaskOptions, callback: RuntimeAsyncCallback): boolean;
    taskAsync(options: IRuntimeAsyncTaskOptions, callback?: RuntimeAsyncCallback): Promise<IRuntimeEnvelope | null> | boolean {
        if (typeof callback === "function") {
            const taskId = this.ensureBinding().taskAsync(options.clientId, options.flag, options.payload ?? null, callback);
            if (taskId > 0 && typeof options.onTaskId === "function") {
                options.onTaskId(taskId);
            }
            return taskId > 0;
        }
        return new Promise<IRuntimeEnvelope | null>((resolve) => {
            const taskId = this.ensureBinding().taskAsync(
                options.clientId,
                options.flag,
                options.payload ?? null,
                (_clientId: number, envelope: IRuntimeEnvelope | null) => {
                    resolve(envelope);
                },
            );
            if (taskId > 0) {
                if (typeof options.onTaskId === "function") {
                    options.onTaskId(taskId);
                }
            } else {
                resolve(null);
            }
        });
    }

    /** 向指定客户端同步阻塞发送普通请求并等待回复 */
    taskSync(options: IRuntimeTaskOptions): IRuntimeEnvelope | null {
        return this.ensureBinding().taskSync(options.clientId, options.flag, options.payload ?? null);
    }

    /* ============================== Stream（流式消息） ============================== */

    /** 向指定客户端发送流式帧（不等待回复），成功返回非零流任务 ID */
    stream(options: IRuntimeStreamOptions): number {
        return this.ensureBinding().stream(
            options.clientId,
            options.taskId ?? 0,
            options.type ?? RuntimeStreamType.Frame,
            options.flag ?? 0,
            options.payload ?? null,
        );
    }

    /** 向指定客户端异步发送流式帧并等待该帧回复（Promise 模式） */
    streamAsync(options: IRuntimeStreamOptions): Promise<IRuntimeEnvelope | null>;
    /** 返回本帧是否提交成功，回调按流 ID 和序号与本帧匹配。 */
    streamAsync(options: IRuntimeStreamOptions, callback: RuntimeAsyncCallback): boolean;
    streamAsync(options: IRuntimeStreamOptions, callback?: RuntimeAsyncCallback): Promise<IRuntimeEnvelope | null> | boolean {
        if (typeof callback === "function") {
            return this.ensureBinding().streamAsync(
                options.clientId,
                options.taskId ?? 0,
                options.type ?? RuntimeStreamType.Frame,
                options.flag ?? 0,
                options.payload ?? null,
                callback,
            );
        }
        return new Promise<IRuntimeEnvelope | null>((resolve) => {
            const ok = this.ensureBinding().streamAsync(
                options.clientId,
                options.taskId ?? 0,
                options.type ?? RuntimeStreamType.Frame,
                options.flag ?? 0,
                options.payload ?? null,
                (_clientId: number, envelope: IRuntimeEnvelope | null) => {
                    resolve(envelope);
                },
            );
            if (!ok) {
                resolve(null);
            }
        });
    }

    /** 向指定客户端同步阻塞发送流式帧并等待该帧回复 */
    streamSync(options: IRuntimeStreamOptions): IRuntimeEnvelope | null {
        return this.ensureBinding().streamSync(
            options.clientId,
            options.taskId ?? 0,
            options.type ?? RuntimeStreamType.Frame,
            options.flag ?? 0,
            options.payload ?? null,
        );
    }

    /* ============================== Event（事件订阅与触发） ============================== */

    /** 向已登记的客户端订阅单向推送一次，找不到对应的 clientId 和 eventId 时返回 false。 */
    event(options: IRuntimeEventOptions): boolean {
        return this.ensureBinding().event(
            options.clientId,
            options.eventId,
            options.payload ?? null,
        );
    }

    /** 异步触发指定事件订阅并等待回复（Promise 模式） */
    eventAsync(options: IRuntimeEventOptions): Promise<IRuntimeEnvelope | null>;
    /** 返回是否提交成功。只有提交成功，才会通过 callback 通知该次推送的结果。 */
    eventAsync(options: IRuntimeEventOptions, callback: RuntimeAsyncCallback): boolean;
    eventAsync(options: IRuntimeEventOptions, callback?: RuntimeAsyncCallback): Promise<IRuntimeEnvelope | null> | boolean {
        if (typeof callback === "function") {
            return this.ensureBinding().eventAsync(
                options.clientId,
                options.eventId,
                options.payload ?? null,
                callback,
            );
        }
        return new Promise<IRuntimeEnvelope | null>((resolve) => {
            const ok = this.ensureBinding().eventAsync(
                options.clientId,
                options.eventId,
                options.payload ?? null,
                (_clientId: number, envelope: IRuntimeEnvelope | null) => {
                    resolve(envelope);
                },
            );
            if (!ok) {
                resolve(null);
            }
        });
    }

    /** 在主线程等待本次推送的回复，订阅不存在、调用失败或取消时返回 null。 */
    eventSync(options: IRuntimeEventOptions): IRuntimeEnvelope | null {
        return this.ensureBinding().eventSync(
            options.clientId,
            options.eventId,
            options.payload ?? null,
        );
    }

    /** 查询指定事件 flag 当前活跃订阅数（flag=0 返回全部事件订阅数） */
    eventCount(flag: number = 0): number {
        return this.ensureBinding().eventCount(flag);
    }

    /** 获取订阅快照。用每项的 clientId 和 id 定位推送目标，flag 为 0 时返回全部。 */
    eventEnvelopes(flag: number = 0): Array<IRuntimeEventItem> {
        return this.ensureBinding().eventEnvelopes(flag);
    }

    /* ============================== Reply & Cancel ============================== */

    /** 向指定客户端发送回复（普通请求回复、流内单步回复或事件回复） */
    reply(options: IRuntimeReplyOptions): boolean {
        return this.ensureBinding().reply(
            options.clientId,
            options.taskId,
            options.payload ?? null,
            options.seq ?? 0,
        );
    }

    /** 以 ERROR 控制位向指定客户端发送错误回复 */
    replyError(options: IRuntimeReplyOptions): boolean {
        return this.ensureBinding().replyError(
            options.clientId,
            options.taskId,
            options.payload ?? null,
            options.seq ?? 0,
        );
    }

    /** 向指定客户端发送取消帧（CANCEL） */
    cancel(options: IRuntimeCancelOptions): boolean {
        return this.ensureBinding().cancel(
            options.clientId,
            options.taskId,
            options.payload ?? null,
            options.seq ?? 0,
        );
    }

    /* ============================== 监听注册与注销 ============================== */

    /** 批量注册一组监听回调（对齐 runtime_on），成功返回非零监听 ID，未注册任何回调返回 0 */
    on(callbacks: IRuntimeCallbacks): number {
        if (callbacks === null || callbacks === undefined) {
            return 0;
        }
        const normalized: IRuntimeCallbacks = {};
        let count = 0;
        if (typeof callbacks.onOpen === "function") { normalized.onOpen = callbacks.onOpen; ++count; }
        if (typeof callbacks.onClose === "function") { normalized.onClose = callbacks.onClose; ++count; }
        if (typeof callbacks.onTask === "function") { normalized.onTask = callbacks.onTask; ++count; }
        if (typeof callbacks.onStream === "function") { normalized.onStream = callbacks.onStream; ++count; }
        if (typeof callbacks.onEvent === "function") { normalized.onEvent = callbacks.onEvent; ++count; }
        if (typeof callbacks.onCancel === "function") { normalized.onCancel = callbacks.onCancel; ++count; }
        if (typeof callbacks.onReply === "function") { normalized.onReply = callbacks.onReply; ++count; }
        if (count === 0) {
            return 0;
        }

        this.ensureBinding();
        const listenerId = g_nextGlobalListenerId++;
        g_globalListeners.set(listenerId, { id: listenerId, owner: this, callbacks: normalized });
        return listenerId;
    }

    /** 按监听 ID 注销通过 on 或 onOpen..onReply 注册的监听（对齐 runtime_off） */
    off(listenerId: number): boolean {
        if (!Number.isInteger(listenerId) || listenerId <= 0) {
            return false;
        }
        return g_globalListeners.delete(listenerId);
    }

    /** 监听客户端连接打开 */
    onOpen(listener: ClientListener): number {
        return typeof listener === "function" ? this.on({ onOpen: listener }) : 0;
    }

    /** 监听客户端连接断开 */
    onClose(listener: ClientListener): number {
        return typeof listener === "function" ? this.on({ onClose: listener }) : 0;
    }

    /** 监听客户端发来的任务请求 */
    onTask(listener: MessageListener): number {
        return typeof listener === "function" ? this.on({ onTask: listener }) : 0;
    }

    /** 监听客户端发来的流消息 */
    onStream(listener: MessageListener): number {
        return typeof listener === "function" ? this.on({ onStream: listener }) : 0;
    }

    /** 监听客户端事件。按位检查 ctrl，Open 表示订阅或更新，End 表示退订或断连，其余为触发。 */
    onEvent(listener: MessageListener): number {
        return typeof listener === "function" ? this.on({ onEvent: listener }) : 0;
    }

    /** 监听未被 sync/async/event 消费的取消帧 */
    onCancel(listener: MessageListener): number {
        return typeof listener === "function" ? this.on({ onCancel: listener }) : 0;
    }

    /** 监听未指定专属回调的有效回复，已取消、重复或未匹配的回复会被丢弃 */
    onReply(listener: MessageListener): number {
        return typeof listener === "function" ? this.on({ onReply: listener }) : 0;
    }
}

/** 默认宿主包装实例，与显式创建的 RuntimeHost 共用原生服务及监听表。 */
export const runtimeHost: RuntimeHost = new RuntimeHost();
