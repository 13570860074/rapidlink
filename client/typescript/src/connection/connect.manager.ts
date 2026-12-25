import { Manager } from "@/application/manager";
import { IRunHostApp } from "@/types/host";
import { ConnectService } from "./connect.service";
import { NativeConnectService } from "./native-connect.service";
import { BrowserConnectService } from "./browser-connect.service";
import { WasmConnectService } from "./wasm-connect.service";

/**
 * 客户端连接管理器：
 * 统一路由本地 WASM 虚拟通道（WasmConnectService）与跨进程连接（NativeConnectService / BrowserConnectService）。
 */
export class ConnectManager extends Manager {
    private readonly m_closeHandlers = new Map<number, Set<() => void>>();

    private m_connectService: ConnectService = null;
    private m_wasmConnectService: WasmConnectService = null;

    private resolveService(clientId: number): ConnectService | null {
        if (this.m_wasmConnectService !== null && this.m_wasmConnectService.hasClient(clientId)) {
            return this.m_wasmConnectService;
        }
        return this.m_connectService;
    }

    async init(): Promise<void> {
        const wasm = new WasmConnectService();
        this.m_wasmConnectService = wasm;
        await wasm.init();
        if (this.m_wasmConnectService !== wasm) {
            return;
        }

        const native = new NativeConnectService();
        this.m_connectService = native;
        if (await native.init() || this.m_connectService !== native) {
            return;
        }
        this.m_connectService = new BrowserConnectService();
        await this.m_connectService.init();
    }

    destroy(): void {
        const wasm = this.m_wasmConnectService;
        const service = this.m_connectService;
        this.m_wasmConnectService = null;
        this.m_connectService = null;
        for (const [clientId, handlers] of this.m_closeHandlers) {
            this.notifyClosed(clientId, handlers);
        }
        wasm?.destroy();
        service?.destroy();
    }

    sendMsg(clientId: number, data: Uint8Array): boolean {
        try {
            return this.resolveService(clientId)?.sendMsg(clientId, data) ?? false;
        } catch {
            return false;
        }
    }

    sendSync(clientId: number, data: Uint8Array): Uint8Array | null {
        return this.resolveService(clientId)?.sendSync(clientId, data) ?? null;
    }

    sendSyncInto(clientId: number, reqBuf: Uint8Array, reqLen: number, replyBuf: Uint8Array): number | undefined {
        return this.resolveService(clientId)?.sendSyncInto?.(clientId, reqBuf, reqLen, replyBuf);
    }

    registerSyncBuffers(reqBuf: Uint8Array | null, replyBuf: Uint8Array | null): boolean {
        return this.m_connectService?.registerSyncBuffers?.(reqBuf, replyBuf) ?? false;
    }

    sendSyncFast(clientId: number, reqLen: number, taskId: number, frameVersion: number): number | undefined {
        return this.resolveService(clientId)?.sendSyncFast?.(clientId, reqLen, taskId, frameVersion);
    }

    takeSyncOverflow(clientId: number): Uint8Array | null {
        return this.resolveService(clientId)?.takeSyncOverflow?.() ?? null;
    }

    isFastChannel(clientId: number): boolean {
        return this.resolveService(clientId)?.isFastChannel(clientId) ?? false;
    }

    onMsg(clientId: number, func: (data: Uint8Array) => void): void {
        this.resolveService(clientId)?.onMsg(clientId, func);
    }

    onClose(clientId: number, func: () => void): void {
        const existing = this.m_closeHandlers.get(clientId);
        if (existing !== undefined) {
            existing.add(func);
            return;
        }
        const handlers = new Set([func]);
        this.m_closeHandlers.set(clientId, handlers);
        this.resolveService(clientId)?.onClose(clientId, () => this.notifyClosed(clientId, handlers));
    }

    private notifyClosed(clientId: number, handlers: Set<() => void>): void {
        if (this.m_closeHandlers.get(clientId) !== handlers) {
            return;
        }
        this.m_closeHandlers.delete(clientId);
        for (const callback of handlers) {
            try {
                callback();
            } catch (error) {
                console.warn("[rapidlink] 连接关闭回调异常", error);
            }
        }
    }

    bindChannel(port: number, func: (clientId: number, app: IRunHostApp) => void, probe: boolean = false): void {
        const service: ConnectService | null =
            this.m_wasmConnectService !== null && this.m_wasmConnectService.hasPort(port)
                ? this.m_wasmConnectService
                : this.m_connectService;
        if (service === null) {
            func(0, null);
            return;
        }
        service.bindChannel(port, func, probe);
    }

    closeChannel(clientId: number): void {
        const handlers = this.m_closeHandlers.get(clientId);
        try {
            this.resolveService(clientId)?.closeChannel(clientId);
        } finally {
            if (handlers !== undefined) {
                this.notifyClosed(clientId, handlers);
            }
        }
    }

    refChannel(clientId: number): void {
        this.resolveService(clientId)?.refChannel(clientId);
    }

    unrefChannel(clientId: number): void {
        this.resolveService(clientId)?.unrefChannel(clientId);
    }

    /** 获取当前进程内已注册的本地 WASM 虚拟宿主列表 */
    localHostApps(): Array<IRunHostApp> {
        return this.m_wasmConnectService !== null ? this.m_wasmConnectService.localHostApps() : [];
    }

    /** 通过原生本地文件锁宿主表读取在线宿主 JSON 字符串（不支持时返回 null） */
    runHostAppsString(): string | null {
        return this.m_connectService?.runHostAppsString() ?? null;
    }
}
