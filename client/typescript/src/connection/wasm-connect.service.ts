import { envelopeProtoVersion } from "@rapidlink/envelope";
import { IRunHostApp } from "@/types/host";
import { EngineEvent } from "@/utils/event";
import { buildInitScriptPacket, ConnectService, parseInitHostEnvelope } from "./connect.service";
import { coerceHostDataBytes, normalizeDomain } from "./host-discovery";
import { supportsAtomicsSyncWait, WasmSabChannel, WasmSabHub } from "./wasm-sab.protocol";

/** 本地 WASM 宿主虚拟端口起始段（与操作系统 TCP 1..65535 端口段严格物理隔离） */
const LOCAL_WASM_PORT_BASE = 100001;

/** 本地 WASM 客户端 ID 号段基址（与 WebSocket / Native clientId 严格隔离，且落入 int32 安全范围） */
const LOCAL_WASM_CLIENT_ID_BASE = 0x10000000;

/* ============================== 本地 WASM 宿主注册表 ============================== */

export interface ILocalHostChannel {
    isOpen(): boolean;
    send(data: Uint8Array): boolean;
    sendSync?(data: Uint8Array): Uint8Array | null;
    onMsg(handler: ((data: Uint8Array) => void) | null): void;
    onClose(handler: (() => void) | null): void;
    close(): void;
}

export interface ILocalHostMetaUpdate {
    hostType?: string;
    domain?: string;
    hostData?: Uint8Array | string | null;
}

export interface ILocalHostOptions {
    /** 宿主类型名称（例如 "wcad" / "oda25.2_wasm32"） */
    hostType: string;
    /** 可选：多租户隔离域名称（默认 "default"） */
    domain?: string;
    /** 可选：初始宿主自定义元数据（Uint8Array 或 UTF-8 字符串） */
    hostData?: Uint8Array | string | null;
    /** 关联的多槽 SharedArrayBuffer Hub（与 createChannel 二选一） */
    hub?: WasmSabHub;
    /** 自定义通道工厂（用于非 SharedArrayBuffer 的 Worker postMessage 桥） */
    createChannel?: (clientId: number, virtualPort: number) => ILocalHostChannel | null;
    /** 自定义存活检测（当未使用 hub 时配合 createChannel 使用） */
    isClosed?: () => boolean;
    /** 可选固定虚拟端口（省略时自动从 100001 递增分配） */
    hostPort?: number;
    /** 可选进程/实例标识（默认 1） */
    processId?: number;
    /** 在允许 Atomics.wait 的 Worker/Node 线程中是否启用 sendAuto 同步快路径（默认 false） */
    allowSyncAuto?: boolean;
}

interface ILocalHostRecord extends IRunHostApp {
    envelopeProtoVersion: number;
    domain: string;
    hostData: Uint8Array;
    hub?: WasmSabHub;
    createChannel?: (clientId: number, virtualPort: number) => ILocalHostChannel | null;
    isClosed?: () => boolean;
    allowSyncAuto: boolean;
}

export interface IRegisteredLocalHost {
    readonly hostPort: number;
    readonly hostType: string;
    readonly domain: string;
    readonly hub?: WasmSabHub;
    /** 动态更新主线程注册表中的 WASM 宿主元数据（可直接接入 Worker 发来的 `type === "host-meta"` 消息） */
    updateMeta(meta: ILocalHostMetaUpdate): boolean;
    /** 动态更新宿主自定义数据 */
    setHostData(data: Uint8Array | string | null): boolean;
    /** 动态更新宿主多租户隔离域 */
    setDomain(domain: string): boolean;
    /** 注销该本地宿主（不会自动 shutdown hub，便于按需控制生命周期） */
    dispose(): void;
}

interface ILocalHostRegistryState {
    nextPort: number;
    hosts: Map<number, ILocalHostRecord>;
}

const g_registrySymbol = Symbol.for("rapidlink.localHosts");

function getRegistryState(): ILocalHostRegistryState {
    const scope = globalThis as Record<symbol, ILocalHostRegistryState | undefined>;
    let state = scope[g_registrySymbol];
    if (state === undefined) {
        state = { nextPort: LOCAL_WASM_PORT_BASE, hosts: new Map() };
        scope[g_registrySymbol] = state;
    }
    return state;
}

function isRecordClosed(record: ILocalHostRecord): boolean {
    if (record.isClosed !== undefined) {
        return record.isClosed();
    }
    if (record.hub !== undefined) {
        return record.hub.isClosed();
    }
    return false;
}

function getLocalHost(hostPort: number): ILocalHostRecord | undefined {
    const state = getRegistryState();
    const record = state.hosts.get(hostPort);
    if (record !== undefined && isRecordClosed(record)) {
        state.hosts.delete(hostPort);
        return undefined;
    }
    return record;
}

/**
 * 动态更新指定虚拟端口 WASM 宿主的元数据（供 Worker `host-meta` 消息同步调用）。
 */
export function updateLocalHostMeta(hostPort: number, meta: ILocalHostMetaUpdate): boolean {
    const record = getLocalHost(hostPort);
    if (record === undefined) {
        return false;
    }
    if (typeof meta.hostType === "string") {
        record.hostType = meta.hostType;
    }
    if (meta.domain !== undefined) {
        record.domain = normalizeDomain(meta.domain);
    }
    if (meta.hostData !== undefined) {
        record.hostData = coerceHostDataBytes(meta.hostData);
    }
    return true;
}

/**
 * 将同页面/同进程中的 WASM 宿主注册到全局本地注册表。
 */
export function registerLocalHost(options: ILocalHostOptions): IRegisteredLocalHost {
    if (options.hub === undefined && options.createChannel === undefined) {
        throw new Error("registerLocalHost requires either options.hub or options.createChannel");
    }
    const state = getRegistryState();
    let port = options.hostPort ?? 0;
    if (port <= 0) {
        while (state.hosts.has(state.nextPort)) {
            state.nextPort++;
        }
        port = state.nextPort++;
    }

    if (options.hub !== undefined) {
        options.hub.setVirtualPort(port);
    }
    const record: ILocalHostRecord = {
        hostPort: port,
        hostType: options.hostType,
        processId: options.processId ?? 1,
        envelopeProtoVersion: envelopeProtoVersion(),
        domain: normalizeDomain(options.domain),
        hostData: coerceHostDataBytes(options.hostData),
        hub: options.hub,
        createChannel: options.createChannel,
        isClosed: options.isClosed,
        allowSyncAuto: options.allowSyncAuto === true,
    };
    state.hosts.set(port, record);

    let disposed = false;
    return {
        get hostPort(): number { return port; },
        get hostType(): string { return record.hostType; },
        get domain(): string { return record.domain; },
        hub: record.hub,
        updateMeta(meta: ILocalHostMetaUpdate): boolean {
            return !disposed && updateLocalHostMeta(port, meta);
        },
        setHostData(data: Uint8Array | string | null): boolean {
            return !disposed && updateLocalHostMeta(port, { hostData: data });
        },
        setDomain(domain: string): boolean {
            return !disposed && updateLocalHostMeta(port, { domain });
        },
        dispose(): void {
            if (!disposed) {
                disposed = true;
                unregisterLocalHost(port);
            }
        },
    };
}

/** 按虚拟端口注销本地 WASM 宿主 */
export function unregisterLocalHost(hostPort: number): boolean {
    return getRegistryState().hosts.delete(hostPort);
}

/** 枚举存活的本地 WASM 宿主（传入 domain 时仅返回匹配该隔离域的宿主） */
export function listLocalHosts(domain?: string): Array<IRunHostApp> {
    const state = getRegistryState();
    const targetDomain = domain !== undefined ? normalizeDomain(domain) : undefined;
    const result: Array<IRunHostApp> = [];
    for (const [port, record] of state.hosts) {
        if (isRecordClosed(record)) {
            state.hosts.delete(port);
            continue;
        }
        const recDomain = normalizeDomain(record.domain);
        if (targetDomain !== undefined && recDomain !== targetDomain) {
            continue;
        }
        result.push({
            hostPort: record.hostPort,
            hostType: record.hostType,
            processId: record.processId,
            envelopeProtoVersion: record.envelopeProtoVersion,
            domain: recDomain,
            hostData: new Uint8Array(record.hostData ?? new Uint8Array(0)),
        });
    }
    return result;
}

/* ============================== WASM SAB 连接后端 ============================== */

enum EWasmClientEvent {
    kClose,
    kMsg,
}

interface IActiveWasmClient {
    channel: ILocalHostChannel;
    event: EngineEvent;
    allowSyncAuto: boolean;
}

/**
 * 本地 WASM SharedArrayBuffer 连接后端（同时支持浏览器主线程、Web Worker 与 Node worker_threads）。
 * 与原生通道共享完全一致的 core 标准 JSON 控制帧握手与 32 字节 Envelope 二进制协议。
 */
export class WasmConnectService extends ConnectService {
    private m_nextClientSeq: number = 1;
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
    localHostApps(domain?: string): Array<IRunHostApp> { return listLocalHosts(domain); }

    sendMsg(clientId: number, data: Uint8Array): boolean {
        return this.m_clients.get(clientId)?.channel.send(data) ?? false;
    }

    sendSync(clientId: number, data: Uint8Array): Uint8Array | null {
        return this.m_clients.get(clientId)?.channel.sendSync?.(data) ?? null;
    }

    isFastChannel(clientId: number): boolean {
        const entry = this.m_clients.get(clientId);
        return entry !== undefined && entry.allowSyncAuto && supportsAtomicsSyncWait();
    }

    onMsg(clientId: number, func: (data: Uint8Array) => void): void {
        this.m_clients.get(clientId)?.event.on(EWasmClientEvent.kMsg, func);
    }

    onClose(clientId: number, func: () => void): void {
        this.m_clients.get(clientId)?.event.on(EWasmClientEvent.kClose, func);
    }

    /** 绑定本地 WASM SharedArrayBuffer 通道并执行与原生通道一致的协议版本握手 */
    bindChannel(port: number, func: (clientId: number, app: IRunHostApp) => void, probe: boolean = false): void {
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
                domain: normalizeDomain(record.domain),
                hostData: new Uint8Array(record.hostData ?? new Uint8Array(0)),
            });
            return;
        }

        const clientId = LOCAL_WASM_CLIENT_ID_BASE + this.m_nextClientSeq++;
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
        let app: IRunHostApp = null;

        const finish = () => {
            if (!this.m_pendingBinds.delete(finish)) return;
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

        this.m_pendingBinds.add(finish);
        const handshakeTimer = setTimeout(finish, 3000);
        boundChannel.onClose(finish);
        boundChannel.onMsg((data: Uint8Array) => {
            const parsed = parseInitHostEnvelope(data);
            if (parsed === null) return;
            const targetVersion = Math.min(parsed.version, envelopeProtoVersion());
            const initPacket = buildInitScriptPacket(targetVersion);
            if (initPacket === null || !boundChannel.send(initPacket)) {
                finish();
                return;
            }
            if (parsed.app !== null) {
                const wireData = parsed.app.hostData;
                app = {
                    envelopeProtoVersion: targetVersion,
                    hostPort: parsed.app.hostPort || record.hostPort,
                    hostType: parsed.app.hostType || record.hostType,
                    processId: parsed.app.processId || record.processId,
                    domain: parsed.app.domain || normalizeDomain(record.domain),
                    hostData: wireData && wireData.byteLength > 0
                        ? wireData
                        : new Uint8Array(record.hostData ?? new Uint8Array(0)),
                };
                updateLocalHostMeta(record.hostPort, {
                    hostType: app.hostType,
                    domain: app.domain,
                    hostData: app.hostData,
                });
            }
            finish();
        });
    }

    closeChannel(clientId: number): void {
        const entry = this.m_clients.get(clientId);
        if (entry === undefined) return;
        entry.channel.onMsg(null);
        entry.channel.onClose(null);
        this.handleChannelClosed(clientId);
        entry.channel.close();
    }

    private handleChannelClosed(clientId: number): void {
        const entry = this.m_clients.get(clientId);
        if (entry === undefined) return;
        this.m_clients.delete(clientId);
        entry.event.emit(EWasmClientEvent.kClose);
    }
}
