import { invokeListener } from "@/utils/event";
import type { IClientHandshakeIdentity, IConnectedHostApp } from "@/types/host";

/** 握手失败时返回 (0, null)，成功时带回通道能力。 */
export type ChannelBindCallback = (clientId: number, app: IConnectedHostApp | null) => void;

/** 底层传输通道服务抽象基类（由 NativeConnectService、BrowserConnectService 与 WasmConnectService 实现） */
export abstract class ConnectService {

    /** 持有尚未完成的握手收尾函数。握手、超时或销毁中最先完成的一方负责通知调用者。 */
    protected readonly m_pendingBinds = new Set<() => void>();

    /** 立即结束握手，释放通道和定时器。每个完成函数会先从集合中移除自身。 */
    protected cancelPendingBinds(): void {
        for (const cancel of Array.from(this.m_pendingBinds)) {
            invokeListener(cancel);
        }
    }

    /** 初始化传输服务，成功启用返回 true */
    abstract init(): Promise<boolean>;
    /** 销毁传输服务并关闭全部活跃连接 */
    abstract destroy(): void;

    /** 此服务实例是否持有该连接。 */
    abstract hasClient(clientId: number): boolean;
    /** 单向发送一帧二进制信封 */
    abstract sendMsg(clientId: number, data: Uint8Array): boolean;
    /** 同步阻塞发送一帧二进制信封并等待回复（不支持同步等待的服务返回 null） */
    abstract sendSync(clientId: number, data: Uint8Array): Uint8Array | null;
    /** 可选：将同步回复直接写入调用方预分配缓冲区 */
    sendSyncInto?(clientId: number, reqBuf: Uint8Array, reqLen: number, replyBuf: Uint8Array): number | undefined;
    /** 可选：预注册可复用的同步收发缓冲区（返回 slotId >= 1，传 null 与 slotId 解除注册） */
    registerSyncBuffers?(reqBuf: Uint8Array | null, replyBuf: Uint8Array | null, slotId?: number): number;
    /** 可选：使用已注册缓冲区槽位执行极速同步收发 */
    sendSyncFast?(clientId: number, reqLen: number, taskId: number, frameVersion: number, slotId: number): number | undefined;
    /** 可选：散聚直写 + 仅载荷回写版极速同步收发 */
    sendRequestSyncFast?(
        clientId: number,
        slotId: number,
        taskId: number,
        flag: number,
        causalityLo: number,
        causalityHi: number,
        payload: Uint8Array,
        destPayload?: Uint8Array | null,
    ): number | undefined;
    /** 可选：返回 4 整数参数极速同步函数，供小载荷零 TypedArray 跨边界直调 */
    getInlineSyncFastFn?(): ((clientId: number, slotId: number, flag: number, payloadLen: number) => number) | undefined;
    /** 可选：提取超出预分配缓冲区容量时暂存的完整同步回复 */
    takeSyncOverflow?(): Uint8Array | null;
    /** 查询指定连接是否处于共享内存/SAB 加速通道模式 */
    abstract isFastChannel(clientId: number): boolean;
    /** 当前通道是否具备显式同步调用能力。 */
    supportsSync(clientId: number): boolean { return this.isFastChannel(clientId); }
    /** sendAuto 默认只在同步能力可用的加速通道上阻塞。 */
    shouldUseSync(clientId: number): boolean { return this.isFastChannel(clientId) && this.supportsSync(clientId); }
    /** 注册指定连接的入站二进制帧回调 */
    abstract onMsg(clientId: number, func: (data: Uint8Array) => void): void;
    /** 注册指定连接的断开回调 */
    abstract onClose(clientId: number, func: () => void): void;
    /** 连接到指定端口并完成握手协商（probe=true 表示仅探测不升级加速通道） */
    abstract bindChannel(
        port: number,
        func: ChannelBindCallback,
        probe: boolean,
        identity?: IClientHandshakeIdentity,
    ): void;
    /** 主动关闭指定连接 */
    abstract closeChannel(clientId: number): void;

    /** 增加连接保活引用计数（默认空实现） */
    refChannel(_clientId: number): void {}
    /** 减少连接保活引用计数（默认空实现） */
    unrefChannel(_clientId: number): void {}

    /** 读取本机在线宿主 JSON（不支持的服务返回 null） */
    readHostRegistryJson(): string | null {
        return null;
    }
}
