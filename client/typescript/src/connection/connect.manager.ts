import { invokeListener } from "@/utils/event";
import { Manager } from "@/application/manager";
import type { IClientHandshakeIdentity, IRunHostApp } from "@/types/host";
import { ConnectService } from "./connect.service";
import { NativeConnectService } from "./native/native-connect.service";
import { BrowserConnectService } from "./browser/browser-connect.service";
import { WasmConnectService } from "./wasm/wasm-connect.service";

/**
 * 客户端连接管理器：
 * 统一路由本地 WASM 虚拟通道（WasmConnectService）与跨进程连接（NativeConnectService / BrowserConnectService）。
 */
export class ConnectManager extends Manager {
    private readonly m_closeHandlers = new Map<number, Set<() => void>>();

    private m_remoteService: ConnectService = null;
    private m_wasmService: WasmConnectService = null;

    private resolveService(clientId: number): ConnectService | null {
        if (this.m_wasmService !== null && this.m_wasmService.hasClient(clientId)) {
            return this.m_wasmService;
        }
        // Native Binding 在同一线程共享，所有按 ID 操作都从这里检查归属。
        return this.m_remoteService?.hasClient(clientId) ? this.m_remoteService : null;
    }

    async init(): Promise<void> {
        const wasm = new WasmConnectService();
        this.m_wasmService = wasm;
        await wasm.init();
        if (this.m_wasmService !== wasm) {
            return;
        }

        const native = new NativeConnectService();
        this.m_remoteService = native;
        if (await native.init() || this.m_remoteService !== native) {
            return;
        }
        this.m_remoteService = new BrowserConnectService();
        await this.m_remoteService.init();
    }

    destroy(): void {
        const wasm = this.m_wasmService;
        const service = this.m_remoteService;
        this.m_wasmService = null;
        this.m_remoteService = null;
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

    registerSyncBuffers(reqBuf: Uint8Array | null, replyBuf: Uint8Array | null, slotId?: number): number {
        return this.m_remoteService?.registerSyncBuffers?.(reqBuf, replyBuf, slotId) ?? 0;
    }

    sendSyncFast(clientId: number, reqLen: number, taskId: number, frameVersion: number, slotId: number): number | undefined {
        return this.resolveService(clientId)?.sendSyncFast?.(clientId, reqLen, taskId, frameVersion, slotId);
    }

    takeSyncOverflow(clientId: number): Uint8Array | null {
        return this.resolveService(clientId)?.takeSyncOverflow?.() ?? null;
    }

    isFastChannel(clientId: number): boolean {
        return this.resolveService(clientId)?.isFastChannel(clientId) ?? false;
    }

    supportsSync(clientId: number): boolean {
        return this.resolveService(clientId)?.supportsSync(clientId) ?? false;
    }

    shouldUseSync(clientId: number): boolean {
        return this.resolveService(clientId)?.shouldUseSync(clientId) ?? false;
    }

    onMsg(clientId: number, func: (data: Uint8Array) => void): void {
        this.resolveService(clientId)?.onMsg(clientId, func);
    }

    onClose(clientId: number, func: () => void): void {
        const service = this.resolveService(clientId);
        if (!service) {
            return;
        }
        const existing = this.m_closeHandlers.get(clientId);
        if (existing !== undefined) {
            existing.add(func);
            return;
        }
        const handlers = new Set([func]);
        this.m_closeHandlers.set(clientId, handlers);
        service.onClose(clientId, () => this.notifyClosed(clientId, handlers));
    }

    private notifyClosed(clientId: number, handlers: Set<() => void>): void {
        if (this.m_closeHandlers.get(clientId) !== handlers) {
            return;
        }
        this.m_closeHandlers.delete(clientId);
        for (const callback of handlers) {
            invokeListener(callback);
        }
    }

    bindChannel(
        port: number,
        func: (clientId: number, app: IRunHostApp) => void,
        probe: boolean = false,
        identity?: IClientHandshakeIdentity,
    ): void {
        const service: ConnectService | null =
            this.m_wasmService !== null && this.m_wasmService.hasPort(port)
                ? this.m_wasmService
                : this.m_remoteService;
        if (service === null) {
            func(0, null);
            return;
        }
        service.bindChannel(port, func, probe, identity);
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
        return this.m_wasmService !== null ? this.m_wasmService.localHostApps() : [];
    }

    /** 通过原生本地文件锁宿主表读取在线宿主 JSON 字符串（不支持时返回 null） */
    readHostRegistryJson(): string | null {
        return this.m_remoteService?.readHostRegistryJson() ?? null;
    }
}
