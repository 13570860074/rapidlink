import type { IClientHandshakeIdentity, IConnectedHostApp, IRunHostApp } from "@/types/host";
import { EngineEvent } from "@/utils/event";
import { ConnectService, type ChannelBindCallback } from "../connect.service";
import { ClientHandshake } from "../handshake";
import { supportsAtomicsSyncWait } from "./wasm-sab.protocol";
import { WasmSabChannel } from "./wasm-sab.channel";
import { allocateLocalClientId, getLocalHost, listLocalHosts, updateLocalHostMeta, type ILocalHostChannel } from "./wasm-host.registry";

enum EWasmClientEvent {
    kClose,
    kMsg,
}

/** 本地连接完成握手后保存的通道、事件分发器和自动等待策略。 */
interface IActiveWasmClient {
    channel: ILocalHostChannel;
    event: EngineEvent;
    allowSyncAuto: boolean;
}

/**
 * 本地 WASM SharedArrayBuffer 连接后端（同时支持浏览器主线程、Web Worker 与 Node worker_threads）。
 * 与原生通道共享完全一致的 core 标准 JSON 控制帧握手与 48 字节 Envelope 二进制协议。
 */
export class WasmConnectService extends ConnectService {
    private m_clients: Map<number, IActiveWasmClient> = new Map();

    async init(): Promise<boolean> {
        return true;
    }

    destroy(): void {
        this.cancelPendingBinds();
        for (const clientId of Array.from(this.m_clients.keys())) {
            this.closeChannel(clientId);
        }
        this.m_clients.clear();
    }

    hasPort(port: number): boolean { return getLocalHost(port) !== undefined; }
    hasClient(clientId: number): boolean { return this.m_clients.has(clientId); }
    localHostApps(): Array<IRunHostApp> { return listLocalHosts(); }

    sendMsg(clientId: number, data: Uint8Array): boolean {
        return this.m_clients.get(clientId)?.channel.send(data) ?? false;
    }

    sendSync(clientId: number, data: Uint8Array): Uint8Array | null {
        return this.m_clients.get(clientId)?.channel.sendSync?.(data) ?? null;
    }

    /** 只有仍打开的 SAB 通道属于共享内存快通道，自定义传输单独检查同步能力。 */
    isFastChannel(clientId: number): boolean {
        const entry = this.m_clients.get(clientId);
        return entry?.channel instanceof WasmSabChannel && entry.channel.isOpen();
    }

    /** 自定义通道可实现自己的同步等待。共享内存通道还要求当前线程允许 Atomics.wait。 */
    override supportsSync(clientId: number): boolean {
        const channel = this.m_clients.get(clientId)?.channel;
        return typeof channel?.sendSync === "function" && channel.isOpen() &&
            (!(channel instanceof WasmSabChannel) || supportsAtomicsSyncWait());
    }

    /** 自动同步需要宿主明确启用，同时确认线程和通道都支持阻塞。 */
    override shouldUseSync(clientId: number): boolean {
        return this.m_clients.get(clientId)?.allowSyncAuto === true &&
            supportsAtomicsSyncWait() && this.supportsSync(clientId);
    }

    onMsg(clientId: number, func: (data: Uint8Array) => void): void {
        this.m_clients.get(clientId)?.event.on(EWasmClientEvent.kMsg, func);
    }

    onClose(clientId: number, func: () => void): void {
        this.m_clients.get(clientId)?.event.on(EWasmClientEvent.kClose, func);
    }

    /** 绑定本地 WASM SharedArrayBuffer 通道并执行与原生通道一致的协议版本握手 */
    bindChannel(
        port: number,
        func: ChannelBindCallback,
        probe: boolean = false,
        identity?: IClientHandshakeIdentity,
    ): void {
        const record = getLocalHost(port);
        if (record === undefined) {
            func(0, null);
            return;
        }
        if (probe) {
            func(0, {
                hostPort: record.hostPort,
                hostType: record.hostType,
                processId: record.processId,
                envelopeProtoVersion: record.envelopeProtoVersion,
                metadata: new Uint8Array(record.metadata ?? new Uint8Array(0)),
            });
            return;
        }

        const clientId = allocateLocalClientId(record.hub);
        if (clientId === 0) {
            func(0, null);
            return;
        }
        let channel: ILocalHostChannel | null = null;
        if (record.createChannel !== undefined) {
            channel = record.createChannel(clientId, record.hostPort);
        } else if (record.hub !== undefined) {
            const slotIndex = record.hub.allocateSlot(clientId);
            if (slotIndex >= 0) {
                channel = new WasmSabChannel(record.hub, slotIndex, clientId);
            }
        }
        if (channel === null) {
            func(0, null);
            return;
        }
        const boundChannel = channel;
        const handshake = new ClientHandshake(identity, frame => boundChannel.send(frame));
        let app: IConnectedHostApp | null = null;

        const finishBind = () => {
            if (!this.m_pendingBinds.delete(finishBind)) {
                return;
            }
            clearTimeout(handshakeTimer);
            if (app !== null) {
                const event = new EngineEvent();
                this.m_clients.set(clientId, { channel: boundChannel, event, allowSyncAuto: record.allowSyncAuto });
                boundChannel.onMsg((frame: Uint8Array) => event.emit(EWasmClientEvent.kMsg, frame));
                boundChannel.onClose(() => this.handleChannelClosed(clientId));
                func(clientId, app);
            } else {
                boundChannel.onMsg(null);
                boundChannel.onClose(null);
                boundChannel.close();
                func(0, null);
            }
        };

        this.m_pendingBinds.add(finishBind);
        const handshakeTimer = setTimeout(finishBind, 3000);
        const receiveHello = (data: Uint8Array) => {
            const parsed = handshake.receive(data);
            if (parsed === null) {
                return;
            }
            // 注册记录可能在握手期间被移除或替换，只有原记录仍有效才能交付连接。
            if (parsed.app !== null && getLocalHost(port) === record) {
                const wireData = parsed.app.metadata;
                app = {
                    ...parsed.app,
                    envelopeProtoVersion: parsed.version,
                    hostPort: parsed.app.hostPort || record.hostPort,
                    hostType: parsed.app.hostType || record.hostType,
                    processId: parsed.app.processId || record.processId,
                    metadata: wireData && wireData.byteLength > 0
                        ? wireData
                        : new Uint8Array(record.metadata ?? new Uint8Array(0)),
                };
                updateLocalHostMeta(record.hostPort, {
                    hostType: app.hostType,
                    metadata: app.metadata,
                });
            }
            finishBind();
        };
        try {
            // 自定义通道允许同步回调，已结束的握手不能再覆盖业务监听器。
            boundChannel.onClose(finishBind);
            if (!this.m_pendingBinds.has(finishBind)) return;
            boundChannel.onMsg(receiveHello);
            if (this.m_pendingBinds.has(finishBind) && !handshake.start()) finishBind();
        } catch (error) {
            // 传输抛错也必须撤销待握手记录和计时器。已完成时抛出的是调用方的异常。
            if (!this.m_pendingBinds.has(finishBind)) throw error;
            finishBind();
        }
    }

    closeChannel(clientId: number): void {
        const entry = this.m_clients.get(clientId);
        if (entry === undefined) {
            return;
        }
        entry.channel.onMsg(null);
        entry.channel.onClose(null);
        this.handleChannelClosed(clientId);
        entry.channel.close();
    }

    /** 被动断开后先清理映射，避免重复派发同一连接的关闭通知。 */
    private handleChannelClosed(clientId: number): void {
        const entry = this.m_clients.get(clientId);
        if (entry === undefined) {
            return;
        }
        this.m_clients.delete(clientId);
        entry.event.emit(EWasmClientEvent.kClose);
    }
}
