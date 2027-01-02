import type { INativeConnectionBinding, INativeRunHostApp, NativeBindingLoader } from "@/types/native";
import type { IClientHandshakeIdentity } from "@/types/host";
import { ConnectService, type ChannelBindCallback } from "../connect.service";
import { NodeKeepAlive } from "@/utils/node-keep-alive";

/** 每个 Runtime 实例独立维护自己创建的连接和关闭通知。 */
interface NativeClientState {
    /** 该连接是否要求保持 Node 事件循环存活，探测连接默认不保活。 */
    refed: boolean;
    onClose?: () => void;
}

/**
 * 基于 node_native 原生 N-API 扩展的跨进程连接服务：
 * 支持本地文件锁宿主表零探测发现、WebSocket 控制面 core 标准 JSON 握手以及自动升级至每连接独占共享内存加速通道（Fast Track）。
 */
export class NativeConnectService extends ConnectService {
    private static m_defaultLoader: NativeBindingLoader | null = null;

    /** 由 Node 入口设置原生绑定加载器，浏览器入口无需导入 Node 模块。 */
    static setDefaultLoader(loader: NativeBindingLoader | null): void {
        NativeConnectService.m_defaultLoader = loader;
    }

    private readonly m_loader: NativeBindingLoader | null;
    private m_nativeBinding: INativeConnectionBinding | null = null;
    /** 共享绑定的实例计数。首个实例初始化原生服务，最后一个实例退出时才销毁。 */
    private static m_bindingUsers: number = 0;
    /** 原生快通道的状态通知由共享绑定统一接收，连接归属另由实例检查。 */
    private static m_fastChannelClients = new Set<number>();
    private m_destroyed = false;
    private readonly m_clients = new Map<number, NativeClientState>();
    private readonly m_keepAlive = new NodeKeepAlive();
    /** 绑定由多个 Runtime 共用，但注册的缓冲区只属于本实例。 */
    private readonly m_syncSlots = new Set<number>();

    constructor(loader: NativeBindingLoader | null = NativeConnectService.m_defaultLoader) {
        super();
        this.m_loader = loader;
    }

    /** 仅检查当前实例已接管的连接，原生层中其他实例的连接不可见。 */
    hasClient(clientId: number): boolean {
        return this.m_clients.has(clientId);
    }

    /** 本实例只持有一份保活引用，任一已建立的连接需要保活时就保留它。 */
    private updateKeepAlive(): void {
        // 在途握手由原生绑定持有 libuv 引用。
        for (const client of this.m_clients.values()) {
            if (client.refed) {
                this.m_keepAlive.set(true);
                return;
            }
        }
        this.m_keepAlive.set(false);
    }

    /** 先摘除状态，关闭回调中可以安全地重连或销毁实例。 */
    private releaseClient(clientId: number): NativeClientState | undefined {
        const client = this.m_clients.get(clientId);
        if (client) {
            this.m_clients.delete(clientId);
            NativeConnectService.m_fastChannelClients.delete(clientId);
            this.updateKeepAlive();
        }
        return client;
    }

    /** 原生模块不可用时允许上层选择浏览器服务。绑定初始化异常交由调用方处理。 */
    async init(): Promise<boolean> {
        if (this.m_loader === null || typeof process === "undefined" || !process.versions?.node) {
            return false;
        }
        try {
            const binding = this.m_loader();
            if (this.m_destroyed || !binding) {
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
        } catch (error) {
            this.destroy();
            throw error;
        }
    }

    /** 撤销未完成的握手并回收本实例的连接和同步缓冲槽，再释放共享绑定引用。 */
    destroy(): void {
        this.m_destroyed = true;
        this.cancelPendingBinds();
        for (const clientId of this.m_clients.keys()) {
            this.closeChannel(clientId);
        }
        if (this.m_nativeBinding !== null) {
            for (const slotId of this.m_syncSlots) {
                this.m_nativeBinding.registerSyncBuffers?.(null, null, slotId);
            }
            this.m_syncSlots.clear();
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

    /** 登记和释放缓冲槽时同步维护本实例的槽位集合，销毁时可逐一归还。 */
    registerSyncBuffers(reqBuf: Uint8Array | null, replyBuf: Uint8Array | null, slotId?: number): number {
        if (reqBuf === null) {
            if (slotId && this.m_syncSlots.delete(slotId)) {
                this.m_nativeBinding?.registerSyncBuffers?.(null, null, slotId);
            }
            return 0;
        }
        const id = this.m_nativeBinding?.registerSyncBuffers?.(reqBuf, replyBuf) ?? 0;
        if (id > 0) {
            this.m_syncSlots.add(id);
        }
        return id;
    }

    sendSyncFast(clientId: number, reqLen: number, taskId: number, frameVersion: number, slotId: number): number | undefined {
        return this.m_nativeBinding?.sendSyncFast?.(clientId, reqLen, taskId, frameVersion, slotId);
    }

    override sendRequestSyncFast(
        clientId: number,
        slotId: number,
        taskId: number,
        flag: number,
        causalityLo: number,
        causalityHi: number,
        payload: Uint8Array,
        destPayload?: Uint8Array | null,
    ): number | undefined {
        return this.m_nativeBinding?.sendRequestSyncFast?.(
            clientId, slotId, taskId, flag, causalityLo, causalityHi, payload, destPayload,
        );
    }

    override getInlineSyncFastFn(): ((clientId: number, slotId: number, flag: number, payloadLen: number) => number) | undefined {
        return this.m_nativeBinding?.sendInlineSyncFast;
    }

    takeSyncOverflow(): Uint8Array | null {
        return this.m_nativeBinding?.takeSyncOverflow?.() ?? null;
    }

    isFastChannel(clientId: number): boolean {
        return NativeConnectService.m_fastChannelClients.has(clientId);
    }

    /** 显式同步调用以原生接口是否可用为准，快通道状态只影响自动选择。 */
    override supportsSync(_clientId: number): boolean {
        return typeof this.m_nativeBinding?.sendSync === "function";
    }

    onMsg(clientId: number, func: (data: Uint8Array) => void): void {
        this.m_nativeBinding?.onMsg(clientId, func);
    }

    onClose(clientId: number, func: () => void): void {
        const client = this.m_clients.get(clientId);
        if (client) {
            client.onClose = func;
        }
    }

    /** 握手成功后先登记连接和关闭回调，再把连接交给业务层。 */
    bindChannel(
        port: number,
        func: ChannelBindCallback,
        probe: boolean = false,
        identity?: IClientHandshakeIdentity,
    ): void {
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
        const binding = this.m_nativeBinding;
        binding.bindChannel(port, (clientId: number, app: INativeRunHostApp | null) => {
            // 若销毁已通知握手失败，迟到的成功连接需要立即关闭，不能再次交付。
            if (!this.m_pendingBinds.delete(cancel)) {
                if (this.m_destroyed && clientId > 0) {
                    binding.closeChannel(clientId);
                }
                return;
            }
            if (clientId > 0 && app !== null) {
                this.m_clients.set(clientId, { refed: !probe });
                binding.onClose(clientId, () => this.releaseClient(clientId)?.onClose?.());
                this.updateKeepAlive();
            }
            func(clientId, app);
        }, probe, identity?.metadata);
    }

    closeChannel(clientId: number): void {
        if (this.releaseClient(clientId)) {
            this.m_nativeBinding?.closeChannel(clientId);
        }
    }

    /** 重复 ref 或 unref 不叠加计数，状态变化时重新计算整个实例的保活需求。 */
    private setRefed(clientId: number, refed: boolean): void {
        const client = this.m_clients.get(clientId);
        if (client && client.refed !== refed) {
            client.refed = refed;
            this.updateKeepAlive();
        }
    }

    override refChannel(clientId: number): void {
        this.setRefed(clientId, true);
    }

    override unrefChannel(clientId: number): void {
        this.setRefed(clientId, false);
    }

    override readHostRegistryJson(): string | null {
        return this.m_nativeBinding?.runHostAppsString() ?? null;
    }
}
