import { IRunHostApp } from "@/types/host";
import { InitClientTask } from "@/task/core/init-client.task";
import { InitHostTask } from "@/task/core/init-host.task";

/** 构造客户端初始化握手信封（委托 InitClientTask，供 BrowserConnectService 与 WasmConnectService 共用） */
export function buildInitScriptPacket(version: number): Uint8Array | null {
    return InitClientTask.buildEnvelope(version);
}

/** 解析宿主发来的初始化握手包（委托 InitHostTask）；非初始化包或解析失败返回 null */
export function parseInitHostEnvelope(
    data: Uint8Array,
): { version: number; app: IRunHostApp | null } | null {
    return InitHostTask.parseEnvelope(data);
}

/** 底层传输通道服务抽象基类（由 NativeConnectService、BrowserConnectService 与 WasmConnectService 实现） */
export abstract class ConnectService {

    protected readonly m_pendingBinds = new Set<() => void>();

    /** 立即结束握手，释放通道和定时器。每个完成函数会先从集合中移除自身。 */
    protected cancelPendingBinds(): void {
        for (const cancel of Array.from(this.m_pendingBinds)) {
            try {
                cancel();
            } catch (error) {
                console.warn("[rapidlink] 取消连接时发生异常", error);
            }
        }
    }

    /** 初始化传输服务，成功启用返回 true */
    abstract init(): Promise<boolean>;
    /** 销毁传输服务并关闭全部活跃连接 */
    abstract destroy(): void;

    /** 单向发送一帧二进制信封 */
    abstract sendMsg(clientId: number, data: Uint8Array): boolean;
    /** 同步阻塞发送一帧二进制信封并等待回复（不支持同步等待的服务返回 null） */
    abstract sendSync(clientId: number, data: Uint8Array): Uint8Array | null;
    /** 可选：将同步回复直接写入调用方预分配缓冲区 */
    sendSyncInto?(clientId: number, reqBuf: Uint8Array, reqLen: number, replyBuf: Uint8Array): number | undefined;
    /** 可选：预注册可复用的同步收发缓冲区 */
    registerSyncBuffers?(reqBuf: Uint8Array | null, replyBuf: Uint8Array | null): boolean;
    /** 可选：使用已注册缓冲区执行极速同步收发 */
    sendSyncFast?(clientId: number, reqLen: number, taskId: number, frameVersion: number): number | undefined;
    /** 可选：提取超出预分配缓冲区容量时暂存的完整同步回复 */
    takeSyncOverflow?(): Uint8Array | null;
    /** 查询指定连接是否处于共享内存/SAB 加速通道模式 */
    abstract isFastChannel(clientId: number): boolean;
    /** 注册指定连接的入站二进制帧回调 */
    abstract onMsg(clientId: number, func: (data: Uint8Array) => void): void;
    /** 注册指定连接的断开回调 */
    abstract onClose(clientId: number, func: () => void): void;
    /** 连接到指定端口并完成握手协商（probe=true 表示仅探测不升级加速通道） */
    abstract bindChannel(port: number, func: (clientId: number, app: IRunHostApp) => void, probe: boolean): void;
    /** 主动关闭指定连接 */
    abstract closeChannel(clientId: number): void;

    /** 增加连接保活引用计数（默认空实现） */
    refChannel(_clientId: number): void {}
    /** 减少连接保活引用计数（默认空实现） */
    unrefChannel(_clientId: number): void {}

    /** 读取本机在线宿主 JSON（不支持的服务返回 null） */
    runHostAppsString(): string | null {
        return null;
    }
}
