import type { INativeConnectionBinding, INativeRunHostApp, NativeBindingLoader } from "@/types/native";
import { IRunHostApp } from "@/types/host";
import { ConnectService } from "./connect.service";

/** Node setInterval 支持的最大 32 位有符号毫秒数（约 24.8 天），避免空闲保活期间产生无意义的定时唤醒 */
const KEEP_ALIVE_INTERVAL_MS = 2147483647;

/**
 * 基于 node_native 原生 N-API 扩展的跨进程连接服务：
 * 支持本地文件锁宿主表零探测发现、WebSocket 控制面 core 标准 JSON 握手以及自动升级至每连接独占共享内存加速通道（Fast Track）。
 */
export class NativeConnectService extends ConnectService {
    private static m_defaultLoader: NativeBindingLoader | null = null;

    static setDefaultLoader(loader: NativeBindingLoader | null): void {
        NativeConnectService.m_defaultLoader = loader;
    }

    private readonly m_loader: NativeBindingLoader | null;
    private m_nativeBinding: INativeConnectionBinding | null = null;
    private static m_bindingUsers: number = 0;
    private static m_fastChannelClients = new Set<number>();
    private m_destroyed = false;
    private m_activeClients: Set<number> = new Set();
    private m_unrefClients: Set<number> = new Set();
    private m_hookedCloseClients: Set<number> = new Set();
    private m_closeCallbacks: Map<number, () => void> = new Map();
    private m_keepAliveTimer: ReturnType<typeof setInterval> | null = null;

    constructor(loader: NativeBindingLoader | null = NativeConnectService.m_defaultLoader) {
        super();
        this.m_loader = loader;
    }

    private hasRefedActiveClient(): boolean {
        for (const clientId of this.m_activeClients) {
            if (!this.m_unrefClients.has(clientId)) {
                return true;
            }
        }
        return false;
    }

    private updateKeepAlive(): void {
        if (this.m_pendingBinds.size > 0 || this.hasRefedActiveClient()) {
            if (this.m_keepAliveTimer === null) {
                this.m_keepAliveTimer = setInterval(() => {}, KEEP_ALIVE_INTERVAL_MS);
            }
            this.m_keepAliveTimer.ref?.();
            return;
        }
        if (this.m_keepAliveTimer !== null) {
            clearInterval(this.m_keepAliveTimer);
            this.m_keepAliveTimer = null;
        }
    }

    private releaseClientState(clientId: number): void {
        NativeConnectService.m_fastChannelClients.delete(clientId);
        this.m_activeClients.delete(clientId);
        this.m_unrefClients.delete(clientId);
        this.updateKeepAlive();
    }

    private ensureNativeCloseHook(clientId: number): void {
        if (clientId <= 0 || this.m_nativeBinding === null || this.m_hookedCloseClients.has(clientId)) {
            return;
        }
        this.m_hookedCloseClients.add(clientId);
        this.m_nativeBinding.onClose(clientId, () => {
            this.m_hookedCloseClients.delete(clientId);
            this.releaseClientState(clientId);
            const callback = this.m_closeCallbacks.get(clientId);
            this.m_closeCallbacks.delete(clientId);
            callback?.();
        });
    }

    async init(): Promise<boolean> {
        if (this.m_loader === null || typeof process === "undefined" || !process.versions?.node) {
            return false;
        }
        try {
            const binding = this.m_loader();
            if (this.m_destroyed || !binding) {
                return false;
            }
            if (typeof binding.bindChannel !== "function" || typeof binding.sendMsg !== "function") {
                return false;
            }
            this.m_nativeBinding = binding;
            if (++NativeConnectService.m_bindingUsers === 1) {
                binding.init();
                binding.onFastChannelState?.((clientId: number, active: boolean) => {
                    if (active) {
                        NativeConnectService.m_fastChannelClients.add(clientId);
                    } else {
                        NativeConnectService.m_fastChannelClients.delete(clientId);
                    }
                });
            }
            return true;
        } catch {
            this.destroy();
            return false;
        }
    }

    destroy(): void {
        this.m_destroyed = true;
        this.cancelPendingBinds();
        for (const clientId of this.m_activeClients) {
            this.m_nativeBinding?.closeChannel(clientId);
        }
        this.m_activeClients.clear();
        this.m_unrefClients.clear();
        this.m_hookedCloseClients.clear();
        this.m_closeCallbacks.clear();
        this.updateKeepAlive();
        if (this.m_nativeBinding !== null) {
            if (--NativeConnectService.m_bindingUsers === 0) {
                this.m_nativeBinding.onFastChannelState?.(null);
                this.m_nativeBinding.destroy();
                NativeConnectService.m_fastChannelClients.clear();
            }
            this.m_nativeBinding = null;
        }
    }

    sendMsg(clientId: number, data: Uint8Array): boolean {
        return this.m_nativeBinding?.sendMsg(clientId, data) ?? false;
    }

    sendSync(clientId: number, data: Uint8Array): Uint8Array | null {
        return this.m_nativeBinding?.sendSync(clientId, data) ?? null;
    }

    sendSyncInto(clientId: number, reqBuf: Uint8Array, reqLen: number, replyBuf: Uint8Array): number | undefined {
        return this.m_nativeBinding?.sendSyncInto?.(clientId, reqBuf, reqLen, replyBuf);
    }

    registerSyncBuffers(reqBuf: Uint8Array | null, replyBuf: Uint8Array | null): boolean {
        return this.m_nativeBinding?.registerSyncBuffers?.(reqBuf, replyBuf) ?? false;
    }

    sendSyncFast(clientId: number, reqLen: number, taskId: number, frameVersion: number): number | undefined {
        return this.m_nativeBinding?.sendSyncFast?.(clientId, reqLen, taskId, frameVersion);
    }

    takeSyncOverflow(): Uint8Array | null {
        return this.m_nativeBinding?.takeSyncOverflow?.() ?? null;
    }

    isFastChannel(clientId: number): boolean {
        return NativeConnectService.m_fastChannelClients.has(clientId);
    }

    onMsg(clientId: number, func: (data: Uint8Array) => void): void {
        this.m_nativeBinding?.onMsg(clientId, func);
    }

    onClose(clientId: number, func: () => void): void {
        if (clientId <= 0) {
            return;
        }
        this.m_closeCallbacks.set(clientId, func);
        this.ensureNativeCloseHook(clientId);
    }

    bindChannel(port: number, func: (clientId: number, app: IRunHostApp) => void, probe: boolean = false): void {
        if (this.m_nativeBinding === null) {
            func(0, null);
            return;
        }
        const cancel = () => {
            if (this.m_pendingBinds.delete(cancel)) {
                func(0, null);
            }
        };
        this.m_pendingBinds.add(cancel);
        this.updateKeepAlive();
        const binding = this.m_nativeBinding;
        binding.bindChannel(port, (clientId: number, app: INativeRunHostApp | null) => {
            if (!this.m_pendingBinds.delete(cancel)) {
                if (this.m_destroyed && clientId > 0) {
                    binding.closeChannel(clientId);
                }
                return;
            }
            if (!probe && clientId > 0 && app !== null) {
                this.m_activeClients.add(clientId);
                this.m_unrefClients.delete(clientId);
                this.ensureNativeCloseHook(clientId);
            }
            this.updateKeepAlive();
            func(clientId, app);
        }, probe);
    }

    closeChannel(clientId: number): void {
        this.releaseClientState(clientId);
        this.m_nativeBinding?.closeChannel(clientId);
    }

    override refChannel(clientId: number): void {
        if (this.m_activeClients.has(clientId) && this.m_unrefClients.delete(clientId)) {
            this.updateKeepAlive();
        }
    }

    override unrefChannel(clientId: number): void {
        if (this.m_activeClients.has(clientId) && !this.m_unrefClients.has(clientId)) {
            this.m_unrefClients.add(clientId);
            this.updateKeepAlive();
        }
    }

    override runHostAppsString(): string | null {
        if (this.m_nativeBinding !== null && typeof this.m_nativeBinding.runHostAppsString === "function") {
            return this.m_nativeBinding.runHostAppsString();
        }
        return null;
    }
}
