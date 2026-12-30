import { ConnectManager } from "@/connection/connect.manager";
import { EventManager } from "@/event/event.manager";
import { TaskManager } from "@/task/task.manager";
import { Manager } from "./manager";

/** 客户端应用容器，按依赖顺序管理事件、任务与连接三大管理器的生命周期。 */
export class Application {
    private readonly m_eventManager = new EventManager(this);
    private readonly m_taskManager = new TaskManager(this);
    private readonly m_connectManager = new ConnectManager(this);
    private readonly m_managers: Manager[] = [
        this.m_eventManager,
        this.m_taskManager,
        this.m_connectManager,
    ];
    private m_loading: Promise<void> | null = null;
    private m_generation: number = 0;

    /** 幂等初始化全部子管理器（并发调用共享同一 Promise） */
    load(): Promise<void> {
        if (this.m_loading === null) {
            this.m_loading = this.initManagers(this.m_generation);
        }
        return this.m_loading;
    }

    /** 按顺序初始化管理器；若中途被 destroy() 递增代次则立即中止 */
    private async initManagers(generation: number): Promise<void> {
        try {
            for (const manager of this.m_managers) {
                await manager.init();
                if (generation !== this.m_generation) {
                    return;
                }
            }
        } catch (error) {
            if (generation === this.m_generation) {
                this.destroy();
            }
            throw error;
        }
    }

    /** 按初始化逆序销毁全部子管理器并递增生命周期代次 */
    destroy(): void {
        if (this.m_loading === null) {
            return;
        }
        this.m_loading = null;
        this.m_generation++;
        for (let i = this.m_managers.length - 1; i >= 0; --i) {
            this.m_managers[i].destroy();
        }
    }

    /** 获取连接管理器 */
    connectManager(): ConnectManager {
        return this.m_connectManager;
    }

    /** 获取内部事件管理器 */
    eventManager(): EventManager {
        return this.m_eventManager;
    }

    /** 获取任务调度管理器 */
    taskManager(): TaskManager {
        return this.m_taskManager;
    }
}
