import { invokeListener } from "@/utils/event";
import { Manager } from "@/application/manager";
import type { IClientHandshakeIdentity, IRunHostApp } from "@/types/host";
import { ConnectService, type ChannelBindCallback } from "./connect.service";
import { NativeConnectService } from "./native/native-connect.service";
import { BrowserConnectService } from "./browser/browser-connect.service";
import { WasmConnectService } from "./wasm/wasm-connect.service";

/**
 * 客户端连接管理器：
 * 统一路由本地 WASM 虚拟通道（WasmConnectService）与跨进程连接（NativeConnectService / BrowserConnectService）。
 */
export class ConnectManager extends Manager {
    /** 每个连接只向传输层注册一次关闭回调，再把通知分发给本地监听器。 */
    private readonly m_closeHandlers = new Map<number, Set<() => void>>();

    /** 跨进程连接优先使用原生服务，无可用原生模块时由浏览器服务接管。 */
    private m_remoteService: ConnectService | null = null;
    /** 同进程 WASM 通道单独管理，可以与跨进程服务同时存在。 */
    private m_wasmService: WasmConnectService | null = null;
    /** 单连接直达缓存，避免高频同步调用重复查询两个服务表。 */
    private m_cachedClientId = 0;
    private m_cachedService: ConnectService | null = null;

    /** 按当前实例实际持有的连接选取服务，避免共享原生绑定时操作其他 Runtime 的通道。 */
    private resolveService(clientId: number): ConnectService | null {
        if (clientId !== 0 && clientId === this.m_cachedClientId) {
            return this.m_cachedService;
        }
        let service: ConnectService | null = null;
        if (this.m_wasmService !== null && this.m_wasmService.hasClient(clientId)) {
            service = this.m_wasmService;
        } else if (this.m_remoteService?.hasClient(clientId)) {
            // Native Binding 在同一线程共享，所有按 ID 操作都从这里检查归属。
            service = this.m_remoteService;
        }
        if (service !== null) {
            this.m_cachedClientId = clientId;
            this.m_cachedService = service;
        }
        return service;
    }

    /** 先启用本地 WASM 服务，再选择跨进程传输。异步初始化返回后需确认实例仍然有效。 */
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

    /** 先解除路由再通知关闭，避免回调期间继续向正在销毁的连接发送数据。 */
    destroy(): void {
        const wasm = this.m_wasmService;
        const service = this.m_remoteService;
        this.m_cachedClientId = 0;
        this.m_cachedService = null;
        this.m_wasmService = null;
        this.m_remoteService = null;
        for (const [clientId, handlers] of this.m_closeHandlers) {
            this.notifyClosed(clientId, handlers);
        }
        wasm?.destroy();
        service?.destroy();
    }

    /** 将编码后的帧交给所属通道。无连接、通道拒绝或发送抛错均返回 false。 */
    sendMsg(clientId: number, data: Uint8Array): boolean {
        try {
            return this.resolveService(clientId)?.sendMsg(clientId, data) ?? false;
        } catch {
            return false;
        }
    }

    /** 阻塞等待原始回复帧。能否在当前线程调用由具体通道判断。 */
    sendSync(clientId: number, data: Uint8Array): Uint8Array | null {
        return this.resolveService(clientId)?.sendSync(clientId, data) ?? null;
    }

    /** 优先将回复写入调用方提供的缓冲区。undefined 表示此路径不可用，可改用普通同步入口。 */
    sendSyncInto(clientId: number, reqBuf: Uint8Array, reqLen: number, replyBuf: Uint8Array): number | undefined {
        return this.resolveService(clientId)?.sendSyncInto?.(clientId, reqBuf, reqLen, replyBuf);
    }

    /** 为原生快路径登记成对的收发缓冲区，0 表示未取得槽位。 */
    registerSyncBuffers(reqBuf: Uint8Array | null, replyBuf: Uint8Array | null, slotId?: number): number {
        return this.m_remoteService?.registerSyncBuffers?.(reqBuf, replyBuf, slotId) ?? 0;
    }

    /** 使用已登记的槽位发送请求，避免每次调用跨原生边界传递两个数组。 */
    sendSyncFast(clientId: number, reqLen: number, taskId: number, frameVersion: number, slotId: number): number | undefined {
        return this.resolveService(clientId)?.sendSyncFast?.(clientId, reqLen, taskId, frameVersion, slotId);
    }

    /** 散聚直写 + 仅载荷回写版极速同步发送 */
    sendRequestSyncFast(
        clientId: number,
        slotId: number,
        taskId: number,
        flag: number,
        causalityLo: number,
        causalityHi: number,
        payload: Uint8Array,
        destPayload?: Uint8Array | null,
    ): number | undefined {
        return this.resolveService(clientId)?.sendRequestSyncFast?.(
            clientId, slotId, taskId, flag, causalityLo, causalityHi, payload, destPayload,
        );
    }

    /** 获取 4 整数参数极速同步函数 */
    getInlineSyncFastFn(clientId: number): ((clientId: number, slotId: number, flag: number, payloadLen: number) => number) | undefined {
        return this.resolveService(clientId)?.getInlineSyncFastFn?.();
    }

    /** 当预分配缓冲区不足时，取出上一次同步调用暂存的完整回复。 */
    takeSyncOverflow(clientId: number): Uint8Array | null {
        return this.resolveService(clientId)?.takeSyncOverflow?.() ?? null;
    }

    /** 判断当前连接是否已启用共享内存或 SAB。 */
    isFastChannel(clientId: number): boolean {
        return this.resolveService(clientId)?.isFastChannel(clientId) ?? false;
    }

    /** 查询能否显式同步调用。部分非共享内存通道也能提供同步等待。 */
    supportsSync(clientId: number): boolean {
        return this.resolveService(clientId)?.supportsSync(clientId) ?? false;
    }

    /** 查询 sendAuto 的选择策略，允许通道具备同步能力但默认使用异步。 */
    shouldUseSync(clientId: number): boolean {
        return this.resolveService(clientId)?.shouldUseSync(clientId) ?? false;
    }

    /** 将收到的完整二进制帧交给本连接的任务层。 */
    onMsg(clientId: number, func: (data: Uint8Array) => void): void {
        this.resolveService(clientId)?.onMsg(clientId, func);
    }

    /** 将同一连接上的多个关闭监听合并到底层的一次通知中。 */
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

    /** 用监听集合的身份区分同号连接，主动关闭和底层断连同时发生也只通知一次。 */
    private notifyClosed(clientId: number, handlers: Set<() => void>): void {
        if (this.m_cachedClientId === clientId) {
            this.m_cachedClientId = 0;
            this.m_cachedService = null;
        }
        if (this.m_closeHandlers.get(clientId) !== handlers) {
            return;
        }
        this.m_closeHandlers.delete(clientId);
        for (const callback of handlers) {
            invokeListener(callback);
        }
    }

    /** 已注册的虚拟端口交给 WASM 服务，其他端口走原生或浏览器连接。 */
    bindChannel(
        port: number,
        func: ChannelBindCallback,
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

    /** 主动关闭后补发尚未收到的关闭通知，底层已经通知过时由 notifyClosed 去重。 */
    closeChannel(clientId: number): void {
        if (this.m_cachedClientId === clientId) {
            this.m_cachedClientId = 0;
            this.m_cachedService = null;
        }
        const handlers = this.m_closeHandlers.get(clientId);
        try {
            this.resolveService(clientId)?.closeChannel(clientId);
        } finally {
            if (handlers !== undefined) {
                this.notifyClosed(clientId, handlers);
            }
        }
    }

    /** 要求支持保活的传输在连接存续期间维持事件循环。 */
    refChannel(clientId: number): void {
        this.resolveService(clientId)?.refChannel(clientId);
    }

    /** 解除本连接的保活要求，保持通道可用。 */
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
