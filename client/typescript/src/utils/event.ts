function isPromiseLike(value: unknown): value is PromiseLike<unknown> {
    return (
        value !== null &&
        (typeof value === "object" || typeof value === "function") &&
        typeof (value as PromiseLike<unknown>).then === "function"
    );
}

interface DispatchResult {
    hasError: boolean;
    error: unknown;
    pendingPromises: Array<PromiseLike<unknown>>;
}

function reportListenerError(error: unknown): void {
    console.warn("[rapidlink] 事件监听器异常", error);
}

/** 同步抛错和异步拒绝都限制在当前监听器内。需要回执时交给任务层处理。 */
export function invokeListener(fn: Function, args: unknown[] = [], receiver?: unknown, result?: DispatchResult): void {
    try {
        const ret = fn.apply(receiver, args);
        if (isPromiseLike(ret)) {
            if (result) {
                result.pendingPromises.push(ret);
            } else {
                ret.then(undefined, reportListenerError);
            }
        }
    } catch (error) {
        if (!result) {
            reportListenerError(error);
        } else if (!result.hasError) {
            result.hasError = true;
            result.error = error;
        }
    }
}

/** 脚本侧轻量事件总线（支持按事件名或监听 ID 精确注销） */
export class EngineEvent {
    private m_nextId = 1;
    private m_listeners = new Map<any, Map<number, Function>>();

    /** 监听事件 */
    on(event: any, fun: Function): number {
        if (typeof fun !== "function") {
            return 0;
        }
        const id = this.m_nextId++;
        let eventListeners = this.m_listeners.get(event);
        if (!eventListeners) {
            eventListeners = new Map<number, Function>();
            this.m_listeners.set(event, eventListeners);
        }
        eventListeners.set(id, fun);
        return id;
    }

    /** 单向通知隔离并报告监听器异常。 */
    emit(event: any, ...args: any[]): void {
        this.dispatch(event, args);
    }

    /** 需要回执时由调用方统一处理首个同步异常和异步拒绝。 */
    emitCapturingError(event: any, ...args: any[]): DispatchResult {
        const result: DispatchResult = { hasError: false, error: undefined, pendingPromises: [] };
        this.dispatch(event, args, result);
        return result;
    }

    private dispatch(event: any, args: any[], result?: DispatchResult): void {
        const listeners = this.m_listeners.get(event);
        if (!listeners) {
            return;
        }
        // 回调可注销监听器或重入派发，本轮按进入时的顺序执行。
        for (const fn of [...listeners.values()]) {
            invokeListener(fn, args, this, result);
        }
    }

    /** 移除事件 */
    removeListener(event: any, fun: any): void {
        const eventListeners = this.m_listeners.get(event);
        if (eventListeners) {
            for (const [id, func] of eventListeners) {
                if (func === fun) {
                    eventListeners.delete(id);
                }
            }
            if (eventListeners.size === 0) {
                this.m_listeners.delete(event);
            }
        }
    }

    /** 通过 ID 移除事件 */
    removeListenerId(id: number): boolean {
        if (!Number.isInteger(id) || id <= 0) {
            return false;
        }
        for (const [event, eventListeners] of this.m_listeners) {
            if (eventListeners.delete(id)) {
                if (eventListeners.size === 0) {
                    this.m_listeners.delete(event);
                }
                return true;
            }
        }
        return false;
    }

    /** 查询指定事件的监听器数量 */
    listenerCount(event: any): number {
        return this.m_listeners.get(event)?.size ?? 0;
    }

    /** 移除所有事件 */
    removeAllListeners(): void {
        this.m_listeners.clear();
    }
}
