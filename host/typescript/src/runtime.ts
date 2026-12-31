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
 * 同一 Node 环境中的 RuntimeHost 共用一组原生回调。成功初始化的实例拥有会话，
 * 其他实例可以独立注册和移除监听，但不能结束会话。
 */
let g_owner: RuntimeHost | null = null;
let g_sharedBinding: INativeRuntimeBinding | null = null;
let g_nextListenerId = 1;
// 注册和注销时更新快照。消息分发只读取全局和当前连接的监听，不遍历其他连接。
let g_globalListeners: readonly FListenerRecord[] = [];
const g_adapters = new Map<number, RuntimeAdapter>();
const g_localListeners = new Map<number, readonly FListenerRecord[]>();
const emptyListeners: readonly FListenerRecord[] = [];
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

/** 已经处理过错误或无需回复时，仍须接住监听器返回的 Promise 拒绝。 */
function ignoreListenerRejection(): void {
    // 单个监听器失败不影响同一轮的其他监听器。
}

/** 按注册快照通知连接变化，监听器在回调中增删注册不会改变本轮遍历。 */
function dispatchClientEvent(select: (cbs: IRuntimeCallbacks) => ClientListener | undefined, clientId: number): void {
    const global = g_globalListeners;
    const local = g_localListeners.get(clientId) ?? emptyListeners;
    for (let i = 0; i < global.length + local.length; ++i) {
        const entry = i < global.length ? global[i] : local[i - global.length];
        const fn = select(entry.callbacks);
        if (fn !== undefined) {
            try {
                const ret: unknown = fn(clientId);
                if (isPromiseLike(ret)) {
                    ret.then(undefined, ignoreListenerRejection);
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
    let handled = false;
    let hasError = false;
    let firstError: unknown;
    // 同步监听器是高频路径。仅遇到异步返回值时分配数组，避免为每一帧合并监听表。
    let pendingPromises: Array<PromiseLike<unknown>> | undefined;
    const global = g_globalListeners;
    const local = g_localListeners.get(clientId) ?? emptyListeners;
    for (let i = 0; i < global.length + local.length; ++i) {
        const entry = i < global.length ? global[i] : local[i - global.length];
        const fn = select(entry.callbacks);
        if (fn !== undefined) {
            handled = true;
            try {
                const ret: unknown = fn(clientId, envelope);
                if (isPromiseLike(ret)) {
                    (pendingPromises ??= []).push(ret);
                }
            } catch (error) {
                if (!hasError) {
                    hasError = true;
                    firstError = error;
                }
            }
        }
    }
    if (shouldReplyError && !handled) {
        sendAutoReplyError(clientId, envelope, new Error("No handler registered"));
        return;
    }

    // 同步重入必须在当前调用栈内完成。若已当场回复，原生层会拒绝重复回包。
    if (shouldReplyError && (hasError || g_sharedBinding?.isInSyncWait())) {
        const error = hasError ? firstError : new Error(
            pendingPromises
                ? "Async handler is not supported during synchronous reentrant wait; reply synchronously"
                : "Deferred reply is not supported during synchronous reentrant wait; reply synchronously",
        );
        sendAutoReplyError(clientId, envelope, error);
        pendingPromises?.forEach(p => p.then(undefined, ignoreListenerRejection));
        return;
    }

    if (pendingPromises) {
        const onRejected = shouldReplyError
            ? (error: unknown) => sendAutoReplyError(clientId, envelope, error)
            : ignoreListenerRejection;
        for (const promise of pendingPromises) {
            promise.then(undefined, onRejected);
        }
    }
}

/** 只安装一组原生回调，后续 RuntimeHost 实例复用同一分发入口。 */
function ensureSharedBinding(): INativeRuntimeBinding {
    if (g_sharedBinding !== null) {
        return g_sharedBinding;
    }
    const binding = loadNativeRuntimeBinding();
    binding.onOpen((clientId) => {
        if (g_owner) g_adapters.set(clientId, new RuntimeAdapter(g_owner, clientId));
        dispatchClientEvent((c) => c.onOpen, clientId);
    });
    binding.onClose((clientId) => {
        try {
            dispatchClientEvent((c) => c.onClose, clientId);
        } finally {
            g_adapters.delete(clientId);
            g_localListeners.delete(clientId);
        }
    });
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

    /** 同一连接共享一个实例，关闭回调结束后失效。 */
    adapter(clientId: number): RuntimeAdapter | null {
        return g_adapters.get(clientId) ?? null;
    }

    adapters(): RuntimeAdapter[] { return Array.from(g_adapters.values()); }

    isFastChannel(clientId: number): boolean {
        return this.ensureBinding().isFastChannel(clientId);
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
            g_globalListeners = g_globalListeners.filter(entry => entry.owner !== this);
            return;
        }
        g_globalListeners = [];
        g_adapters.clear();
        g_localListeners.clear();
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

    /** 优先复用调用方提供的缓冲区，未提供或容量不足时返回独立的完整回复。 */
    taskSync(options: IRuntimeTaskOptions, buffer?: Uint8Array | null): IRuntimeEnvelope | null {
        return syncTask(this.ensureBinding(), options.clientId, options, buffer);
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
        const listenerId = g_nextListenerId++;
        g_globalListeners = [...g_globalListeners, { id: listenerId, owner: this, callbacks: normalized }];
        return listenerId;
    }

    /** 按监听 ID 注销通过 on 或 onOpen..onReply 注册的监听（对齐 runtime_off） */
    off(listenerId: number): boolean {
        if (!Number.isInteger(listenerId) || listenerId <= 0) {
            return false;
        }
        const previous = g_globalListeners;
        g_globalListeners = previous.filter(entry => entry.id !== listenerId);
        return previous.length !== g_globalListeners.length;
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

/** 对流的每种操作分别移除 clientId，保留 Open 和后续帧对 taskId 的不同约束。 */
type Local<T> = T extends unknown ? Omit<T, "clientId"> : never;
type LocalCallback = (reply: IRuntimeEnvelope | null) => void;
type LocalListener = (message: IRuntimeEnvelope) => void;

function syncTask(binding: INativeRuntimeBinding, id: number, options: Local<IRuntimeTaskOptions>, destination?: Uint8Array | null) {
    if (!destination) return binding.taskSync(id, options.flag, options.payload ?? null);
    const reply = binding.taskSync(id, options.flag, options.payload ?? null, destination);
    // 兼容仍只支持三个参数的旧版 addon。
    if (reply && reply.payload.buffer !== destination.buffer && reply.payload.length <= destination.length) {
        destination.set(reply.payload);
        reply.payload = destination.subarray(0, reply.payload.length);
    }
    return reply;
}

/** 绑定一条已握手连接，使用 RuntimeHost.adapter(clientId) 获取。 */
export class RuntimeAdapter {
    /** @internal */
    constructor(private readonly host: RuntimeHost, private readonly id: number) {}

    /** 关闭后返回 0。即使后续会话复用了 ID，旧适配器也无法操作新连接。 */
    clientId(): number { return g_adapters.get(this.id) === this ? this.id : 0; }
    clientInfo(): IRuntimeClientInfo | null { return this.host.clientInfo(this.clientId()); }
    isFastChannel(): boolean { return this.host.isFastChannel(this.clientId()); }
    isWaitingSync(): boolean { return this.clientId() !== 0 && this.host.isInSyncWait(); }
    close(): boolean { return this.host.closeClient(this.clientId()); }

    // 高频任务直接传递业务字段，避免每次调用都展开一份带 clientId 的临时参数。
    task(options: Local<IRuntimeTaskOptions>): number {
        return ensureSharedBinding().task(this.clientId(), options.flag, options.payload ?? null);
    }

    /** 容量足够时 payload 引用 buffer 的有效区间，复用前请先处理上一条回复。 */
    taskSync(options: Local<IRuntimeTaskOptions>, buffer?: Uint8Array | null): IRuntimeEnvelope | null {
        return syncTask(ensureSharedBinding(), this.clientId(), options, buffer);
    }

    taskAsync(options: Local<IRuntimeAsyncTaskOptions>): Promise<IRuntimeEnvelope | null>;
    taskAsync(options: Local<IRuntimeAsyncTaskOptions>, callback: LocalCallback): boolean;
    taskAsync(options: Local<IRuntimeAsyncTaskOptions>, callback?: LocalCallback) {
        const request = { ...options, clientId: this.clientId() };
        return callback ? this.host.taskAsync(request, (_, reply) => callback(reply)) : this.host.taskAsync(request);
    }

    stream(options: Local<IRuntimeStreamOptions>): number {
        return this.host.stream({ ...options, clientId: this.clientId() });
    }
    streamSync(options: Local<IRuntimeStreamOptions>): IRuntimeEnvelope | null {
        return this.host.streamSync({ ...options, clientId: this.clientId() });
    }

    streamAsync(options: Local<IRuntimeStreamOptions>): Promise<IRuntimeEnvelope | null>;
    streamAsync(options: Local<IRuntimeStreamOptions>, callback: LocalCallback): boolean;
    streamAsync(options: Local<IRuntimeStreamOptions>, callback?: LocalCallback) {
        const request = { ...options, clientId: this.clientId() };
        return callback ? this.host.streamAsync(request, (_, reply) => callback(reply)) : this.host.streamAsync(request);
    }

    event(options: Local<IRuntimeEventOptions>): boolean {
        return this.host.event({ ...options, clientId: this.clientId() });
    }
    eventSync(options: Local<IRuntimeEventOptions>): IRuntimeEnvelope | null {
        return this.host.eventSync({ ...options, clientId: this.clientId() });
    }

    eventAsync(options: Local<IRuntimeEventOptions>): Promise<IRuntimeEnvelope | null>;
    eventAsync(options: Local<IRuntimeEventOptions>, callback: LocalCallback): boolean;
    eventAsync(options: Local<IRuntimeEventOptions>, callback?: LocalCallback) {
        const request = { ...options, clientId: this.clientId() };
        return callback ? this.host.eventAsync(request, (_, reply) => callback(reply)) : this.host.eventAsync(request);
    }

    reply(options: Local<IRuntimeReplyOptions>): boolean {
        return this.host.reply({ ...options, clientId: this.clientId() });
    }
    replyError(options: Local<IRuntimeReplyOptions>): boolean {
        return this.host.replyError({ ...options, clientId: this.clientId() });
    }
    cancel(options: Local<IRuntimeCancelOptions>): boolean {
        return this.host.cancel({ ...options, clientId: this.clientId() });
    }

    /** 更新连接自己的监听快照。派发中的增删只对下一轮消息生效。 */
    private listen(callbacks: IRuntimeCallbacks): number {
        if (!this.clientId()) return 0;
        const id = g_nextListenerId++;
        const previous = g_localListeners.get(this.id) ?? emptyListeners;
        g_localListeners.set(this.id, [...previous, { id, owner: this.host, callbacks }]);
        return id;
    }

    onClose(fn: () => void): number { return this.listen({ onClose: () => fn() }); }
    onTask(fn: LocalListener): number { return this.listen({ onTask: (_, message) => fn(message) }); }
    onStream(fn: LocalListener): number { return this.listen({ onStream: (_, message) => fn(message) }); }
    onEvent(fn: LocalListener): number { return this.listen({ onEvent: (_, message) => fn(message) }); }
    onCancel(fn: LocalListener): number { return this.listen({ onCancel: (_, message) => fn(message) }); }
    onReply(fn: LocalListener): number { return this.listen({ onReply: (_, message) => fn(message) }); }

    off(listenerId: number): boolean {
        const previous = g_localListeners.get(this.clientId());
        if (!previous) return false;
        const next = previous.filter(entry => entry.id !== listenerId);
        g_localListeners.set(this.id, next);
        return next.length !== previous.length;
    }
}

/** 默认宿主包装实例，与显式创建的 RuntimeHost 共用原生服务及监听表。 */
export const runtimeHost: RuntimeHost = new RuntimeHost();
