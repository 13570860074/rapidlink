import { loadNativeRuntimeBinding } from "./native-binding";
import { RuntimeStreamType } from "./types";
import type {
    INativeRuntimeBinding,
    IRuntimeCallbacks,
    IRuntimeCancelOptions,
    IRuntimeEnvelope,
    IRuntimeEventItem,
    IRuntimeEventOptions,
    IRuntimeHostInfo,
    IRuntimeInitOptions,
    IRuntimeReplyOptions,
    IRuntimeStreamOptions,
    IRuntimeTaskOptions,
    RuntimeAsyncCallback,
} from "./types";

type MessageListener = (clientId: number, envelope: IRuntimeEnvelope) => void;
type ClientListener = (clientId: number) => void;

interface FListenerRecord {
    readonly id: number;
    readonly owner: RuntimeHost;
    readonly callbacks: IRuntimeCallbacks;
}

/**
 * 进程级原生回调共享分发中心：
 * 底层 C++ Runtime 与 N-API Addon 为单进程（单 napi_env）单例，通过统一监听表转发，
 * 避免构造多个 RuntimeHost 包装实例时互相覆盖原生回调，并保证 destroy() 与 C/C++/C#/Python 一致清空全部监听。
 */
let g_sharedBinding: INativeRuntimeBinding | null = null;
let g_nextGlobalListenerId = 1;
const g_globalListeners = new Map<number, FListenerRecord>();

function dispatchClientEvent(select: (cbs: IRuntimeCallbacks) => ClientListener | undefined, clientId: number): void {
    if (g_globalListeners.size === 0) {
        return;
    }
    const snapshot = Array.from(g_globalListeners.values());
    for (const entry of snapshot) {
        const fn = select(entry.callbacks);
        if (fn !== undefined) {
            try {
                fn(clientId);
            } catch {
                // 单个业务监听器抛错不影响其余监听器与主循环
            }
        }
    }
}

function dispatchEnvelopeEvent(
    select: (cbs: IRuntimeCallbacks) => MessageListener | undefined,
    clientId: number,
    envelope: IRuntimeEnvelope,
): void {
    if (g_globalListeners.size === 0) {
        return;
    }
    const snapshot = Array.from(g_globalListeners.values());
    for (const entry of snapshot) {
        const fn = select(entry.callbacks);
        if (fn !== undefined) {
            try {
                fn(clientId, envelope);
            } catch {
                // 单个业务监听器抛错不影响其余监听器与主循环
            }
        }
    }
}

function ensureSharedBinding(): INativeRuntimeBinding {
    if (g_sharedBinding !== null) {
        return g_sharedBinding;
    }
    const binding = loadNativeRuntimeBinding();
    binding.onOpen((clientId) => dispatchClientEvent((c) => c.onOpen, clientId));
    binding.onClose((clientId) => dispatchClientEvent((c) => c.onClose, clientId));
    binding.onTask((clientId, env) => dispatchEnvelopeEvent((c) => c.onTask, clientId, env));
    binding.onStream((clientId, env) => dispatchEnvelopeEvent((c) => c.onStream, clientId, env));
    binding.onEvent((clientId, env) => dispatchEnvelopeEvent((c) => c.onEvent, clientId, env));
    binding.onCancel((clientId, env) => dispatchEnvelopeEvent((c) => c.onCancel, clientId, env));
    binding.onReply((clientId, env) => dispatchEnvelopeEvent((c) => c.onReply, clientId, env));
    g_sharedBinding = binding;
    return binding;
}

/**
 * Node.js / Electron 侧 RapidLink 宿主服务端运行时封装。
 * 与 C / C++ (`runtime::RuntimeHost`) / C# (`RuntimeHost`) / Python (`RuntimeHost`) 共享一致心智模型。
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

    /** 查询当前宿主已绑定的业务监听端口（未启动时返回 0） */
    boundPort(): number {
        return this.ensureBinding().boundPort();
    }

    /** 设置宿主类型标识 */
    setHostType(hostType: string): boolean {
        return this.ensureBinding().setHostType(hostType);
    }

    /** 设置多租户隔离域名称（null/undefined/空串恢复为 "default"） */
    setDomain(domain?: string | null): boolean {
        return this.ensureBinding().setDomain(domain ?? null);
    }

    /** 设置或更新宿主自定义元数据（支持 Uint8Array 或 UTF-8 字符串，null/空字节清空，最大 256 KB） */
    setHostData(data?: Uint8Array | string | null): boolean {
        return this.ensureBinding().setHostData(data ?? null);
    }

    /** 枚举当前隔离域下本机所有存活宿主记录（支持宿主间相互发现） */
    listHosts(): Array<IRuntimeHostInfo> {
        return this.ensureBinding().listHosts();
    }

    /** 启动宿主服务端（循环探测绑定 12500..12529 首可用 WebSocket/HTTP 同端口服务并注册到本地文件锁宿主表） */
    init(options?: IRuntimeInitOptions | null): boolean {
        return this.ensureBinding().init(options ?? null);
    }

    /** 销毁宿主服务端、释放本地宿主锁文件并清空全部已注册监听（对齐 runtime_destroy 语义） */
    destroy(): void {
        g_globalListeners.clear();
        if (g_sharedBinding !== null) {
            g_sharedBinding.destroy();
        }
    }

    /** 分配下一个偶数任务/流 ID */
    nextTaskId(): number {
        return this.ensureBinding().nextTaskId();
    }

    /* ============================== Task（普通请求） ============================== */

    /** 向指定客户端发送普通请求（不等待回复），成功返回非零任务 ID */
    task(options: IRuntimeTaskOptions): number {
        return this.ensureBinding().task(options.clientId, options.flag, options.payload ?? null);
    }

    /** 向指定客户端异步发送普通请求并等待回复（Promise 模式：失败、取消或断连时解析为 null） */
    taskAsync(options: IRuntimeTaskOptions): Promise<IRuntimeEnvelope | null>;
    /** 向指定客户端异步发送普通请求并通过单次回调接收回复（回调模式：返回本地提交是否成功） */
    taskAsync(options: IRuntimeTaskOptions, callback: RuntimeAsyncCallback): boolean;
    taskAsync(options: IRuntimeTaskOptions, callback?: RuntimeAsyncCallback): Promise<IRuntimeEnvelope | null> | boolean {
        if (typeof callback === "function") {
            return this.ensureBinding().taskAsync(options.clientId, options.flag, options.payload ?? null, callback);
        }
        return new Promise<IRuntimeEnvelope | null>((resolve) => {
            const ok = this.ensureBinding().taskAsync(
                options.clientId,
                options.flag,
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
    /** 向指定客户端异步发送流式帧并通过单次回调接收回复（回调模式） */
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

    /** 单向触发指定事件订阅（不等待回复） */
    event(options: IRuntimeEventOptions): boolean {
        return this.ensureBinding().event(
            options.clientId,
            options.eventId,
            options.payload ?? null,
        );
    }

    /** 异步触发指定事件订阅并等待回复（Promise 模式） */
    eventAsync(options: IRuntimeEventOptions): Promise<IRuntimeEnvelope | null>;
    /** 异步触发指定事件订阅并通过单次回调接收回复（回调模式） */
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

    /** 同步触发指定事件订阅并在主线程等待回复 */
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

    /** 查询指定事件 flag 当前活跃订阅快照（flag=0 返回全部订阅） */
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

    /** 向指定客户端发送取消帧（CANCEL） */
    cancel(options: IRuntimeCancelOptions): boolean {
        return this.ensureBinding().cancel(
            options.clientId,
            options.taskId,
            options.payload ?? null,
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

    /** 监听客户端事件订阅/退订/断连消息（ctrl=Open 订阅，ctrl=End 退订或断连） */
    onEvent(listener: MessageListener): number {
        return typeof listener === "function" ? this.on({ onEvent: listener }) : 0;
    }

    /** 监听未被 sync/async/event 消费的取消帧 */
    onCancel(listener: MessageListener): number {
        return typeof listener === "function" ? this.on({ onCancel: listener }) : 0;
    }

    /** 监听未被 sync/async 消费的兜底回复 */
    onReply(listener: MessageListener): number {
        return typeof listener === "function" ? this.on({ onReply: listener }) : 0;
    }
}

/** 默认运行时宿主实例 */
export const runtimeHost: RuntimeHost = new RuntimeHost();
export const runtime: RuntimeHost = runtimeHost;
