import { Application } from "./application";
import { discoverRemoteHostsViaHttp, parseHostsDiscoveryJson } from "@/connection/host-discovery";
import type { IRunHostApp, IRunHostAppsOptions } from "@/types/host";

/** 同一应用容器共享连接和任务状态。宿主发现不依赖上层使用适配器还是直接通道。 */
export abstract class ClientBase {
    constructor(protected readonly m_application = new Application()) {}

    /** 初始化全部底层管理器与传输层 */
    async init(): Promise<void> {
        await this.m_application.load();
    }

    /** 关闭全部连接，尚未交付的专属回复回调以 null 结算。已排队的 Promise 续体仍可执行。 */
    destroy(): void {
        this.m_application.destroy();
    }

    /** 发现当前在线宿主列表（合并同页/同进程 WASM 虚拟宿主与本机文件锁/宿主同端口 HTTP 发现结果） */
    runHostApps(func: (list: Array<IRunHostApp>) => void, options?: IRunHostAppsOptions): void {
        const connectManager = this.m_application.connectManager();
        const localApps: Array<IRunHostApp> = connectManager.localHostApps();

        // Node.js 原生环境：直接从本地文件锁宿主表零网络探测读取在线宿主列表
        if (typeof process !== "undefined" && Boolean(process.versions?.node)) {
            const appsJson: string | null = connectManager.readHostRegistryJson();
            if (appsJson !== null) {
                const nativeApps = parseHostsDiscoveryJson(appsJson, false) ?? [];
                func([...localApps, ...nativeApps]);
                return;
            }
        }

        const shouldScanRemote = options?.scanRemotePorts ?? (localApps.length === 0);
        if (!shouldScanRemote) {
            func([...localApps]);
            return;
        }

        // 浏览器或无原生扩展环境：通过 12500..12529 宿主同端口 HTTP 发现接口获取在线宿主表
        const timeoutMs = options?.httpTimeoutMs ?? 350;
        void discoverRemoteHostsViaHttp(timeoutMs).then(
            (remoteApps) => func([...localApps, ...remoteApps]),
            () => func([...localApps]),
        );
    }

    /** Promise 异步发现当前在线宿主列表 */
    runHostAppsAsync(options?: IRunHostAppsOptions): Promise<Array<IRunHostApp>> {
        return new Promise((resolve) => {
            this.runHostApps(resolve, options);
        });
    }
}
