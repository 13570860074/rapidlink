import { EnvelopeCtrl } from "@rapidlink/envelope";
import type {
    IRuntimeEnvelope, IRuntimeEventOptions, IRuntimeSubscriptionOptions, RuntimeEventHandler,
} from "@/types/message";
import type { TaskManager } from "./task.manager";
import { eventMessage, subscriptionMessage } from "./task-messages";

interface Listener {
    readonly handle: number;
    readonly fn: RuntimeEventHandler;
}

interface Subscription {
    readonly id: number;
    readonly flag: number;
    readonly filter: Uint8Array;
    // 不带回调的调用方保留原始 eventId，可继续用它主动触发事件。
    references: number;
    listeners: readonly Listener[];
}

const empty = new Uint8Array(0);
// 客户端分配的事件 ID 为奇数。本地句柄只用偶数，不能误退另一条远端订阅。
let nextHandle = 2;

function equalBytes(a: Uint8Array, b: Uint8Array): boolean {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

/** 每条连接独立持有。只在登记时比较过滤参数，收包按远端 ID 直接查找。 */
export class EventSubscriptions {
    private readonly byFlag = new Map<number, Set<Subscription>>();
    private readonly byId = new Map<number, Subscription>();
    private readonly byHandle = new Map<number, Subscription>();

    constructor(private readonly tasks: TaskManager, private readonly clientId: number) {}

    subscribe(options: IRuntimeSubscriptionOptions, fn?: RuntimeEventHandler): number {
        const { flag, eventId } = options;
        const filter = options.payload ?? empty;
        if (!(filter instanceof Uint8Array) || (fn !== undefined && typeof fn !== "function")) return 0;

        let sub = this.find(flag, filter);
        if (!sub || eventId) {
            // 显式 Open 只允许更新独占的原始订阅，不能改变其他调用者的过滤条件。
            const old = eventId ? this.byId.get(eventId) : undefined;
            if (eventId && (fn || (sub && sub !== old))) return 0;
            if (old && (old.references !== 1 || old.listeners.length)) return 0;

            const id = this.tasks.send(this.clientId, subscriptionMessage(options));
            if (!id) return 0;
            if (old) this.drop(old);
            sub = this.add(id, flag, filter);
        }
        if (!fn) {
            sub.references++;
            return sub.id;
        }
        const handle = nextHandle;
        nextHandle += 2;
        // 注册和移除时替换数组。派发期间即使发生重入也无需逐帧复制。
        sub.listeners = [...sub.listeners, { handle, fn }];
        this.byHandle.set(handle, sub);
        return handle;
    }

    private find(flag: number, filter: Uint8Array): Subscription | undefined {
        const group = this.byFlag.get(flag);
        if (!group) return;
        for (const item of group) {
            if (equalBytes(item.filter, filter)) return item;
        }
    }

    private add(id: number, flag: number, payload: Uint8Array): Subscription {
        const sub: Subscription = {
            id, flag, filter: payload.length ? new Uint8Array(payload) : empty, references: 0, listeners: [],
        };
        let group = this.byFlag.get(flag);
        if (!group) {
            group = new Set();
            this.byFlag.set(flag, group);
        }
        group.add(sub);
        this.byId.set(id, sub);
        return sub;
    }

    private drop(sub: Subscription): void {
        this.byId.delete(sub.id);
        const group = this.byFlag.get(sub.flag)!;
        group.delete(sub);
        if (!group.size) this.byFlag.delete(sub.flag);
        for (const entry of sub.listeners) this.byHandle.delete(entry.handle);
    }

    unsubscribe(target: IRuntimeEventOptions | number | RuntimeEventHandler): boolean {
        if (typeof target === "function") {
            let removed = false;
            for (const sub of this.byId.values()) {
                if (this.remove(sub, target)) removed = true;
            }
            return removed;
        }
        if (typeof target === "number" && target % 2 === 0) {
            const sub = this.byHandle.get(target);
            return !!sub && this.remove(sub, target);
        }
        const options = typeof target === "number" ? { eventId: target } : target;
        const sub = this.byId.get(options.eventId);
        if (!sub?.references) return false;
        if (sub.references === 1 && !sub.listeners.length) {
            return this.end(sub, options);
        }
        sub.references--;
        return true;
    }

    /** 只有最后一份登记才发送 End。提交失败时保留本地登记，允许重试。 */
    private end(sub: Subscription, options: IRuntimeEventOptions): boolean {
        if (!this.tasks.send(this.clientId, eventMessage(options, true))) return false;
        this.drop(sub);
        return true;
    }

    private remove(sub: Subscription, target: number | RuntimeEventHandler): boolean {
        const keep = sub.listeners.filter(entry => entry.handle !== target && entry.fn !== target);
        if (keep.length === sub.listeners.length) return false;
        if (!keep.length && !sub.references) {
            return this.end(sub, { eventId: sub.id, flag: sub.flag });
        }
        for (const entry of sub.listeners) {
            if (entry.handle === target || entry.fn === target) this.byHandle.delete(entry.handle);
        }
        sub.listeners = keep;
        return true;
    }

    /** End 仅撤销本地登记，不能再向对端发送 End 或调用业务处理器。 */
    match(id: number, ctrl: number): readonly Listener[] | undefined {
        const sub = this.byId.get(id);
        if (!sub) return;
        if (ctrl & EnvelopeCtrl.End) {
            this.drop(sub);
            return sub.listeners.length ? [] : undefined;
        }
        return sub.listeners.length ? sub.listeners : undefined;
    }
}

/** 同步回调不创建 Promise。异步回调按登记顺序接续，只合并最后一份字节结果。 */
export function dispatchSubscription(
    listeners: readonly Listener[], message: IRuntimeEnvelope, syncWait: boolean,
    start = 0, result: Uint8Array = empty,
): Uint8Array | Promise<Uint8Array> {
    for (let i = start; i < listeners.length; i++) {
        try {
            const { fn } = listeners[i];
            const value = fn(message);
            if (value instanceof Uint8Array) {
                result = value;
            } else if (value && typeof value.then === "function") {
                const pending = Promise.resolve(value).catch(reportError);
                // 同步等待栈中微任务无法执行，此时只采用当场返回的字节。
                if (!syncWait) {
                    return pending.then(bytes => dispatchSubscription(
                        listeners, message, false, i + 1, bytes instanceof Uint8Array ? bytes : result,
                    ));
                }
            }
        } catch (error) {
            reportError(error);
        }
    }
    return result;
}

function reportError(error: unknown): void {
    console.warn("[rapidlink] 事件订阅回调异常", error);
}
