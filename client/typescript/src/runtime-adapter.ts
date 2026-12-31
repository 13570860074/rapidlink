import type { ConnectManager } from "./connection/connect.manager";
import {
    cancelMessage, eventMessage, replyMessage, streamMessage, subscriptionMessage, taskMessage,
} from "./task/task-messages";
import { ETaskEventType, requestAsync, type TaskManager } from "./task/task.manager";
import type { IRunHostApp } from "./types/host";
import type {
    IRuntimeEnvelope, RuntimeAsyncCallback, IRuntimeTaskOptions,
    IRuntimeAsyncTaskOptions, IRuntimeStreamOptions, IRuntimeSubscriptionOptions,
    IRuntimeEventOptions, IRuntimeReplyOptions, IRuntimeCancelOptions,
} from "./types/message";
import { EngineEvent } from "./utils/event";


/** 同一 JS 环境中的独立 SDK 副本也能识别实例，绑定不依赖构造函数身份。 */
const binding = Symbol.for("rapidlink.client.adapter.v1");

/**
 * 只按公开方法检查注册参数。业务包内联 SDK 声明后，两个副本的 protected 成员
 * 在 TypeScript 中来源不同。保留链式方法的 this 返回值，避免它们再次引用具体的类。
 */
export interface RuntimeAdapterInstance extends Omit<RuntimeAdapter, "ref" | "unref"> {
    ref(): this;
    unref(): this;
}

export class AdapterBinding {
    readonly events = new EngineEvent();
    state: "idle" | "pending" | "cancelled" | "open" | "closed" = "idle";
    tasks: TaskManager | null = null;
    connections: ConnectManager | null = null;
    id = 0;
    host: IRunHostApp | null = null;

    constructor(readonly adapter: RuntimeAdapter) {}

    /** 立即撤销发送能力。已匹配回复和关闭通知仍由原连接的任务队列按序派发。 */
    detach(): void {
        this.tasks = null;
        this.connections = null;
        this.id = 0;
        this.host = null;
        if (this.state === "open") this.state = "closed";
    }
}

/** 将内部槽排除在公开实例类型之外，避免不同 npm 副本的 unique symbol 造成类型不兼容。 */
function bindingOf(adapter: RuntimeAdapterInstance): AdapterBinding {
    return (adapter as RuntimeAdapterInstance & { [binding]: AdapterBinding })[binding];
}

/** 在发起握手前占用实例，防止两个 Client 同时绑定同一对象。 */
export function reserveAdapter(adapter: RuntimeAdapterInstance): AdapterBinding | null {
    const slot = adapter && bindingOf(adapter);
    if (slot?.state !== "idle" || slot.adapter !== adapter) return null;
    slot.state = "pending";
    return slot;
}

/**
 * 由业务方构造的单连接适配器。可在注册前添加监听器，成功打开后只属于这一条连接。
 * 所有收发沿用绑定它的 RuntimeClient 的任务表、同步调用链和传输通道。
 */
export class RuntimeAdapter {
    constructor() {
        Object.defineProperty(this, binding, { value: new AdapterBinding(this) });
    }

    /** 尚未连接或已经断开时为 0。 */
    clientId(): number { return bindingOf(this).id; }

    /** 返回握手确认的宿主信息，未绑定时为 null。 */
    hostInfo(): IRunHostApp | null { return bindingOf(this).host; }

    /** 只关闭本连接。在握手完成前调用会拒绝本次绑定。 */
    close(): void {
        const slot = bindingOf(this);
        if (slot.connections) slot.connections.closeChannel(slot.id);
        else if (slot.state === "pending") slot.state = "cancelled";
    }

    /** 保持此连接对 Node 事件循环的引用。 */
    ref(): this {
        const { connections, id } = bindingOf(this);
        connections?.refChannel(id);
        return this;
    }

    /** 允许 Node 在没有其他工作时自然退出。 */
    unref(): this {
        const { connections, id } = bindingOf(this);
        connections?.unrefChannel(id);
        return this;
    }

    isFastChannel(): boolean {
        const { connections, id } = bindingOf(this);
        return connections?.isFastChannel(id) ?? false;
    }

    supportsSync(): boolean {
        const { connections, id } = bindingOf(this);
        return connections?.supportsSync(id) ?? false;
    }

    /** 同步等待状态属于当前 JS 线程，可能由另一条连接发起。 */
    isWaitingSync(): boolean {
        return bindingOf(this).tasks?.isWaitingSync() ?? false;
    }

    /** 单向提交任务，失败时返回 0。连接 ID 始终取自本实例。 */
    task(options: IRuntimeTaskOptions): number {
        const { tasks, id } = bindingOf(this);
        return tasks?.send(id, taskMessage(options)) ?? 0;
    }

    /** 同步等待期间允许同链反调。 */
    taskSync(options: IRuntimeTaskOptions): IRuntimeEnvelope | null {
        const { tasks, id } = bindingOf(this);
        return tasks?.sendSync(id, taskMessage(options)) ?? null;
    }

    /** 回调只接收本连接的回复，未能提交时返回 false 且不调用回调。 */
    taskAsync(options: IRuntimeAsyncTaskOptions): Promise<IRuntimeEnvelope | null>;
    taskAsync(options: IRuntimeAsyncTaskOptions, callback: RuntimeAsyncCallback): boolean;
    taskAsync(options: IRuntimeAsyncTaskOptions, callback?: RuntimeAsyncCallback) {
        const { tasks, id } = bindingOf(this);
        return requestAsync(tasks, id, taskMessage(options), callback, options.onTaskId);
    }

    /** 打开流时返回新 ID，后续帧需提供同一 taskId。 */
    stream(options: IRuntimeStreamOptions): number {
        const { tasks, id } = bindingOf(this);
        const message = streamMessage(options);
        return message ? tasks?.send(id, message) ?? 0 : 0;
    }

    streamSync(options: IRuntimeStreamOptions): IRuntimeEnvelope | null {
        const { tasks, id } = bindingOf(this);
        const message = streamMessage(options);
        return message ? tasks?.sendSync(id, message) ?? null : null;
    }

    streamAsync(options: IRuntimeStreamOptions): Promise<IRuntimeEnvelope | null>;
    streamAsync(options: IRuntimeStreamOptions, callback: RuntimeAsyncCallback): boolean;
    streamAsync(options: IRuntimeStreamOptions, callback?: RuntimeAsyncCallback) {
        const { tasks, id } = bindingOf(this);
        return requestAsync(tasks, id, streamMessage(options), callback);
    }

    /** 远端订阅 ID 和 onEvent 返回的本地监听 ID 相互独立。 */
    subscribe(options: IRuntimeSubscriptionOptions): number {
        const { tasks, id } = bindingOf(this);
        return tasks?.send(id, subscriptionMessage(options)) ?? 0;
    }

    unsubscribe(options: IRuntimeEventOptions): boolean {
        const { tasks, id } = bindingOf(this);
        return (tasks?.send(id, eventMessage(options, true)) ?? 0) !== 0;
    }

    event(options: IRuntimeEventOptions): boolean {
        const { tasks, id } = bindingOf(this);
        return (tasks?.send(id, eventMessage(options)) ?? 0) !== 0;
    }

    eventSync(options: IRuntimeEventOptions): IRuntimeEnvelope | null {
        const { tasks, id } = bindingOf(this);
        return tasks?.sendSync(id, eventMessage(options)) ?? null;
    }

    eventAsync(options: IRuntimeEventOptions): Promise<IRuntimeEnvelope | null>;
    eventAsync(options: IRuntimeEventOptions, callback: RuntimeAsyncCallback): boolean;
    eventAsync(options: IRuntimeEventOptions, callback?: RuntimeAsyncCallback) {
        const { tasks, id } = bindingOf(this);
        return requestAsync(tasks, id, eventMessage(options), callback);
    }

    /** 回执使用收到的 id 和 seq，不需要自行维护调用链。 */
    reply(options: IRuntimeReplyOptions): boolean {
        const { tasks, id } = bindingOf(this);
        return (tasks?.send(id, replyMessage(options)) ?? 0) !== 0;
    }

    replyError(options: IRuntimeReplyOptions): boolean {
        const { tasks, id } = bindingOf(this);
        return (tasks?.send(id, replyMessage(options, true)) ?? 0) !== 0;
    }

    cancel(options: IRuntimeCancelOptions): boolean {
        const { tasks, id } = bindingOf(this);
        return (tasks?.send(id, cancelMessage(options)) ?? 0) !== 0;
    }

    /** 直接借用底层同步回复视图，下一次同步调用前应解析或复制。 */
    protected sendRequestSync(flag: number, payload: Uint8Array): Uint8Array | null {
        const { tasks, id } = bindingOf(this);
        return tasks?.sendRequestSync(id, flag, payload) ?? null;
    }

    /** 开关连接的通知只属于本实例，关闭前先结算所有在途请求。 */
    onOpen(fn: () => void): number { return bindingOf(this).events.on(ETaskEventType.kOpen, fn); }
    onClose(fn: () => void): number { return bindingOf(this).events.on(ETaskEventType.kClose, fn); }

    /** 监听本连接指定类别的消息，回调直接收到业务消息。 */
    onTask(fn: (message: IRuntimeEnvelope) => void): number { return bindingOf(this).events.on(ETaskEventType.kTask, fn); }
    onStream(fn: (message: IRuntimeEnvelope) => void): number { return bindingOf(this).events.on(ETaskEventType.kStream, fn); }
    onEvent(fn: (message: IRuntimeEnvelope) => void): number { return bindingOf(this).events.on(ETaskEventType.kEvent, fn); }
    onCancel(fn: (message: IRuntimeEnvelope) => void): number { return bindingOf(this).events.on(ETaskEventType.kCancel, fn); }
    onReply(fn: (message: IRuntimeEnvelope) => void): number { return bindingOf(this).events.on(ETaskEventType.kReply, fn); }

    /** 仅移除当前适配器的本地监听器。 */
    off(listenerId: number): boolean { return bindingOf(this).events.removeListenerId(listenerId); }
}
