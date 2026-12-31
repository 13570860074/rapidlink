import { ClientBase } from "./application/client-base";
import { openChannel } from "./connection/open-channel";
import { reserveAdapter, type RuntimeAdapter, type RuntimeAdapterInstance } from "./runtime-adapter";
import type { IConnectChannelOptions, IRunHostApp } from "./types/host";

/** 负责发现宿主和管理适配器，具体业务请求由各连接的 RuntimeAdapter 发起。 */
export class RuntimeClient extends ClientBase {
    /**
     * 将业务方创建的适配器绑定到发现的宿主或已知端口。握手失败可重试，
     * 正在注册或曾经打开过的实例不能再次绑定。回调在 onOpen 后收到注册结果。
     */
    registerAdapter(host: IRunHostApp | number, adapter: RuntimeAdapterInstance, callback: (ok: boolean) => void, options?: IConnectChannelOptions): void {
        const port = typeof host === "number" ? host : host?.hostPort;
        const slot = Number.isInteger(port) && port > 0 && port <= 0x7fffffff ? reserveAdapter(adapter) : null;
        if (!slot) {
            callback(false);
            return;
        }
        // 自定义传输也可能在启动握手时同步抛错。回调中的再次注册属于下一次尝试。
        const registration = { slot, completed: false };
        try {
            openChannel(this.m_application, port, id => {
                registration.completed = true;
                if (!id && slot.state !== "closed") slot.state = "idle";
                callback(id !== 0);
            }, options, registration);
        } catch (error) {
            if (registration.completed) throw error;
            registration.completed = true;
            slot.connections?.closeChannel(slot.id);
            slot.state = "idle";
            callback(false);
        }
    }

    /** 注册传入的实例，调用者保留原对象及其具体业务类型。 */
    registerAdapterAsync(host: IRunHostApp | number, adapter: RuntimeAdapterInstance, options?: IConnectChannelOptions): Promise<boolean> {
        return new Promise(resolve => this.registerAdapter(host, adapter, resolve, options));
    }

    /** 返回已公开且仍在线的适配器快照。修改返回数组不会影响现有连接。 */
    adapters(): RuntimeAdapter[] {
        return this.m_application.taskManager().adapters();
    }

    /** 根据本客户端的连接 ID 查询原实例，握手中和已关闭的连接返回 null。 */
    findAdapter(clientId: number): RuntimeAdapter | null {
        return this.m_application.taskManager().findAdapter(clientId);
    }

    /** 适配器已可从连接表中查到，可在回调中直接使用其业务方法。 */
    onOpen(fn: (adapter: RuntimeAdapter) => void): number {
        return this.m_application.taskManager().onAdapterOpen(fn);
    }

    /** 在途调用结算后通知关闭，参数为注册时传入的原实例。 */
    onClose(fn: (adapter: RuntimeAdapter) => void): number {
        return this.m_application.taskManager().onAdapterClose(fn);
    }

    /** 移除本客户端的全局生命周期监听。 */
    off(listenerId: number): boolean {
        return this.m_application.taskManager().off(listenerId);
    }
}

let g_runtimeClient: RuntimeClient | null = null;
const g_boundMethods: Map<PropertyKey, Function> = new Map();

/** 首次使用时才创建默认实例，避免仅导入 SDK 就初始化应用容器。 */
function defaultInstance(): RuntimeClient {
    if (g_runtimeClient === null) {
        g_runtimeClient = new RuntimeClient();
    }
    return g_runtimeClient;
}

/** 默认客户端。按属性缓存绑定后的方法，解构调用时仍能访问同一实例。 */
export const runtimeClient: RuntimeClient = new Proxy({} as RuntimeClient, {
    get: (_target, prop) => {
        const instance = defaultInstance();
        const cached = g_boundMethods.get(prop);
        if (cached !== undefined) {
            return cached;
        }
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
