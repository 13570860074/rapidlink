/** 脚本侧轻量事件总线（支持按事件名或监听 ID 精确注销） */
export class EngineEvent {
    private m_nextId = 0;
    private m_listeners = new Map<any, Map<number, Function>>();

    /** 监听事件 */
    on(event: any, fun: Function): number {
        const id = this.m_nextId++;
        let eventListeners = this.m_listeners.get(event);
        if (!eventListeners) {
            eventListeners = new Map<number, Function>();
            this.m_listeners.set(event, eventListeners);
        }
        eventListeners.set(id, fun);
        return id;
    }

    /** 触发事件 */
    emit(event: any, ...args: any[]): void {
        const eventListeners = this.m_listeners.get(event);
        if (eventListeners) {
            for (const func of [...eventListeners.values()]) {
                func.call(this, ...args);
            }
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
    removeListenerId(id: number): void {
        for (const [event, eventListeners] of this.m_listeners) {
            if (eventListeners.delete(id)) {
                if (eventListeners.size === 0) {
                    this.m_listeners.delete(event);
                }
                return;
            }
        }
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
