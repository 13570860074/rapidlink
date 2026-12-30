import { MAX_WIRE_FRAME_BYTES } from "@/wire-limits";
export const enum EWasmSabSlotState {
    Free = 0,
    Connecting = 1,
    Open = 2,
    Closing = 3,
}

/** 虚拟端口与 TCP 端口分段，并且必须能原样存入共享头的 Int32 字段。 */
export function checkVirtualPort(port: number): void {
    if (!Number.isInteger(port) || port <= 65535 || port > 0x7fffffff) {
        throw new RangeError("WASM virtual port must be an integer in 65536..2147483647");
    }
}

/** 与 FWasmSabHub 对齐的 Int32 索引，头部和每槽控制区的大小以字节计。 */
export const WASM_SAB_PROTOCOL = {
    MAGIC: 0x52504c57,
    VERSION: 1,
    HEADER_BYTES: 64,
    HEADER_I32_COUNT: 16,
    SLOT_CTRL_BYTES: 32,
    SLOT_CTRL_I32_COUNT: 8,
    DEFAULT_MAX_CLIENTS: 4,
    MAX_CLIENTS_LIMIT: 32,
    DEFAULT_CHUNK_CAPACITY: 1024 * 1024,
    MAX_MESSAGE_BYTES: MAX_WIRE_FRAME_BYTES,

    HDR_MAGIC: 0,
    HDR_VERSION: 1,
    HDR_MAX_CLIENTS: 2,
    HDR_CHUNK_CAPACITY: 3,
    HDR_WAKE_SEQ: 4,
    HDR_WAKE_WAITING: 5,
    HDR_HOST_CLOSED: 6,
    HDR_REPLY_WAKE_SEQ: 7,
    HDR_LAST_CLIENT_ID: 8,
    HDR_VIRTUAL_PORT: 9,

    SLOT_STATE: 0,
    SLOT_CLIENT_ID: 1,
    SLOT_REQ_SEQ: 2,
    SLOT_REQ_SIZE: 3,
    SLOT_REQ_LEN: 3,
    SLOT_REP_SEQ: 4,
    SLOT_REP_SIZE: 5,
    SLOT_REP_LEN: 5,
    SLOT_REP_NOTIFY_SEQ: 6,
    SLOT_REP_WAITING: 7,
    SLOT_STATE_FREE: EWasmSabSlotState.Free,
    SLOT_STATE_OPENING: EWasmSabSlotState.Connecting,
    SLOT_STATE_OPEN: EWasmSabSlotState.Open,
    SLOT_STATE_CLOSING: EWasmSabSlotState.Closing,
} as const;

let g_cachedSupportsSyncWait: boolean | null = null;

/** 检测当前 JS 线程是否允许调用同步阻塞 Atomics.wait（浏览器主线程为 false，Worker / Node 为 true） */
export function supportsAtomicsSyncWait(): boolean {
    if (g_cachedSupportsSyncWait !== null) {
        return g_cachedSupportsSyncWait;
    }
    if (typeof SharedArrayBuffer !== "function" || typeof Atomics !== "object" || typeof Atomics.wait !== "function") {
        g_cachedSupportsSyncWait = false;
        return false;
    }
    try {
        Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 1, 0);
        g_cachedSupportsSyncWait = true;
    } catch {
        g_cachedSupportsSyncWait = false;
    }
    return g_cachedSupportsSyncWait;
}
