import { EngineEvent } from "@/utils/event";
import { Manager } from "../application/manager";

export enum EEventState {
    /** 脚本和宿主连接 */
    kScriptHostBridge_Open,
    /** 脚本和宿主连接关闭 */
    kScriptHostBridge_Close,
    /** 脚本和宿主的消息 */
    kScriptHostBridge_RecvMsg,
}

/** 事件管理器 */
export class EventManager extends Manager {
    private m_event: EngineEvent = new EngineEvent();

    /** 初始化 */
    async init(): Promise<void> {
    }

    destroy(): void {
        this.m_event.removeAllListeners();
    }

    /** 监听事件 */
    on(event: any, fun: Function): number {
        return this.m_event.on(event, fun);
    }

    /** 触发事件 */
    emit(event: number, ...param: any[]): void {
        this.m_event.emit(event, ...param);
    }
}
