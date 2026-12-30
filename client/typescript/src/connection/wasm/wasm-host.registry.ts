import { envelopeProtoVersion } from "@rapidlink/envelope";
import type { IRunHostApp } from "@/types/host";
import { coerceMetadataBytes } from "../host-discovery";
import type { WasmSabHub } from "./wasm-sab.hub";
import { checkVirtualPort } from "./wasm-sab.protocol";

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
    metadata?: Uint8Array | string | null;
}

export interface ILocalHostOptions {
    /** 宿主类型名称（例如 "wcad" / "oda25.2_wasm32"） */
    hostType: string;
    /** 可选：初始宿主自定义元数据（Uint8Array 或 UTF-8 字符串） */
    metadata?: Uint8Array | string | null;
    /** 关联的多槽 SharedArrayBuffer Hub（与 createChannel 二选一） */
    hub?: WasmSabHub;
    /** 自定义通道工厂（用于非 SharedArrayBuffer 的 Worker postMessage 桥） */
    createChannel?: (clientId: number, virtualPort: number) => ILocalHostChannel | null;
    /** 自定义存活检测（当未使用 hub 时配合 createChannel 使用） */
    isClosed?: () => boolean;
    /** 固定虚拟端口须为 65536..2147483647 的整数，省略时从 100001 自动分配。 */
    hostPort?: number;
    /** 可选进程/实例标识（默认 1） */
    processId?: number;
    /** 在允许 Atomics.wait 的 Worker/Node 线程中是否启用 sendAuto 同步快路径（默认 false） */
    allowSyncAuto?: boolean;
}

interface ILocalHostRecord extends IRunHostApp {
    envelopeProtoVersion: number;
    metadata: Uint8Array;
    hub?: WasmSabHub;
    createChannel?: (clientId: number, virtualPort: number) => ILocalHostChannel | null;
    isClosed?: () => boolean;
    allowSyncAuto: boolean;
}

export interface IRegisteredLocalHost {
    readonly hostPort: number;
    readonly hostType: string;
    readonly hub?: WasmSabHub;
    /** 动态更新主线程注册表中的 WASM 宿主元数据（可直接接入 Worker 发来的 `type === "host-meta"` 消息） */
    updateMeta(meta: ILocalHostMetaUpdate): boolean;
    /** 动态更新宿主元数据 */
    setMetadata(metadata: Uint8Array | string | null): boolean;
    /** 注销该本地宿主（不会自动 shutdown hub，便于按需控制生命周期） */
    dispose(): void;
}

interface ILocalHostRegistryState {
    nextPort: number;
    lastClientId: number;
    hosts: Map<number, ILocalHostRecord>;
}

const g_registrySymbol = Symbol.for("rapidlink.localHosts");

function getRegistryState(): ILocalHostRegistryState {
    const scope = globalThis as Record<symbol, ILocalHostRegistryState | undefined>;
    let state = scope[g_registrySymbol];
    if (state === undefined) {
        state = { nextPort: LOCAL_WASM_PORT_BASE, lastClientId: LOCAL_WASM_CLIENT_ID_BASE, hosts: new Map() };
        scope[g_registrySymbol] = state;
    }
    return state;
}

/** 同一 JS 环境内的不同 Runtime 和 Hub 共用号段，同一 Hub 跨 Worker 再做原子分配。 */
export function allocateLocalClientId(hub?: WasmSabHub): number {
    const state = getRegistryState();
    const last = state.lastClientId ?? LOCAL_WASM_CLIENT_ID_BASE;
    const id = hub ? hub.reserveClientId(last) : last + 1;
    if (id <= 0 || id > 0x7fffffff) {
        return 0;
    }
    state.lastClientId = id;
    return id;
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

export function getLocalHost(hostPort: number): ILocalHostRecord | undefined {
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
    if (meta.metadata !== undefined) {
        record.metadata = coerceMetadataBytes(meta.metadata);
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
    let port = options.hostPort;
    if (port === undefined) {
        while (state.hosts.has(state.nextPort)) {
            state.nextPort++;
        }
        if (state.nextPort > 0x7fffffff) {
            throw new RangeError("No WASM virtual ports available");
        }
        port = state.nextPort++;
    } else {
        checkVirtualPort(port);
    }

    if (options.hub !== undefined) {
        options.hub.setVirtualPort(port);
    }
    const record: ILocalHostRecord = {
        hostPort: port,
        hostType: options.hostType,
        processId: options.processId ?? 1,
        envelopeProtoVersion: envelopeProtoVersion(),
        metadata: coerceMetadataBytes(options.metadata),
        hub: options.hub,
        createChannel: options.createChannel,
        isClosed: options.isClosed,
        allowSyncAuto: options.allowSyncAuto === true,
    };
    state.hosts.set(port, record);

    const isCurrent = () => state.hosts.get(port) === record;
    return {
        get hostPort(): number { return port; },
        get hostType(): string { return record.hostType; },
        hub: record.hub,
        updateMeta(meta: ILocalHostMetaUpdate): boolean {
            return isCurrent() && updateLocalHostMeta(port, meta);
        },
        setMetadata(metadata: Uint8Array | string | null): boolean {
            return isCurrent() && updateLocalHostMeta(port, { metadata });
        },
        dispose(): void {
            if (isCurrent()) {
                state.hosts.delete(port);
            }
        },
    };
}

/** 按虚拟端口注销本地 WASM 宿主 */
export function unregisterLocalHost(hostPort: number): boolean {
    return getRegistryState().hosts.delete(hostPort);
}

/** 枚举存活的本地 WASM 宿主 */
export function listLocalHosts(): Array<IRunHostApp> {
    const state = getRegistryState();
    const result: Array<IRunHostApp> = [];
    for (const [port, record] of state.hosts) {
        if (isRecordClosed(record)) {
            state.hosts.delete(port);
            continue;
        }
        result.push({
            hostPort: record.hostPort,
            hostType: record.hostType,
            processId: record.processId,
            envelopeProtoVersion: record.envelopeProtoVersion,
            metadata: new Uint8Array(record.metadata ?? new Uint8Array(0)),
        });
    }
    return result;
}
