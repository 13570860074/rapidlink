import {
    EnvelopeType,
    envelopeHeaderSize,
    envelopePayloadId,
    envelopePayloadLen,
    envelopePayloadSeq,
    envelopePayloadType,
    envelopePayloadVersion,
} from "@rapidlink/envelope";

/** 与 C++ FWasmSabHub 完全对齐的 SharedArrayBuffer 二进制协议常量 */
const WASM_SAB_MAGIC = 0x52504C57;
const WASM_SAB_VERSION = 1;
const WASM_SAB_HEADER_BYTES = 64;
const WASM_SAB_HEADER_I32_COUNT = 16;
const WASM_SAB_SLOT_CTRL_BYTES = 32;
const WASM_SAB_DEFAULT_MAX_CLIENTS = 4;
const WASM_SAB_MAX_CLIENTS_LIMIT = 32;
const WASM_SAB_DEFAULT_CHUNK_CAPACITY = 1024 * 1024;
const WASM_SAB_MAX_MESSAGE_BYTES = 64 * 1024 * 1024;

/** Header Int32 索引（[8] 保留对齐，保持 64 字节固定头部） */
const HDR_MAGIC = 0;
const HDR_VERSION = 1;
const HDR_MAX_CLIENTS = 2;
const HDR_CHUNK_CAPACITY = 3;
const HDR_WAKE_SEQ = 4;
const HDR_WAKE_WAITING = 5;
const HDR_HOST_CLOSED = 6;
const HDR_REPLY_WAKE_SEQ = 7;
const HDR_VIRTUAL_PORT = 9;

/** Per-Slot Control Int32 索引 */
const SLOT_STATE = 0;
const SLOT_CLIENT_ID = 1;
const SLOT_REQ_SEQ = 2;
const SLOT_REQ_SIZE = 3;
const SLOT_REP_SEQ = 4;
const SLOT_REP_SIZE = 5;
const SLOT_REP_NOTIFY_SEQ = 6;
const SLOT_REP_WAITING = 7;

export const enum EWasmSabSlotState {
    Free = 0,
    Connecting = 1,
    Open = 2,
    Closing = 3,
}

/** SharedArrayBuffer 共享环形缓冲区协议常量（供 WasmSabHub / headless worker 共用） */
export const WASM_SAB_PROTOCOL = {
    MAGIC: WASM_SAB_MAGIC,
    VERSION: WASM_SAB_VERSION,
    HEADER_BYTES: WASM_SAB_HEADER_BYTES,
    HEADER_I32_COUNT: WASM_SAB_HEADER_I32_COUNT,
    SLOT_CTRL_BYTES: WASM_SAB_SLOT_CTRL_BYTES,
    DEFAULT_MAX_CLIENTS: WASM_SAB_DEFAULT_MAX_CLIENTS,
    MAX_CLIENTS_LIMIT: WASM_SAB_MAX_CLIENTS_LIMIT,
    DEFAULT_CHUNK_CAPACITY: WASM_SAB_DEFAULT_CHUNK_CAPACITY,
    MAX_MESSAGE_BYTES: WASM_SAB_MAX_MESSAGE_BYTES,
    HDR_MAGIC,
    HDR_VERSION,
    HDR_MAX_CLIENTS,
    HDR_CHUNK_CAPACITY,
    HDR_WAKE_SEQ,
    HDR_WAKE_WAITING,
    HDR_HOST_CLOSED,
    HDR_REPLY_WAKE_SEQ,
    HDR_VIRTUAL_PORT,
    SLOT_STATE,
    SLOT_CLIENT_ID,
    SLOT_REQ_SEQ,
    SLOT_REQ_SIZE,
    SLOT_REQ_LEN: SLOT_REQ_SIZE,
    SLOT_REP_SEQ,
    SLOT_REP_SIZE,
    SLOT_REP_LEN: SLOT_REP_SIZE,
    SLOT_REP_NOTIFY_SEQ,
    SLOT_REP_WAITING,
    SLOT_EXTRA_META: SLOT_REP_WAITING,
    SLOT_STATE_FREE: EWasmSabSlotState.Free,
    SLOT_STATE_OPENING: EWasmSabSlotState.Connecting,
    SLOT_STATE_OPEN: EWasmSabSlotState.Open,
    SLOT_STATE_CLOSING: EWasmSabSlotState.Closing,
} as const;

export interface IWasmSabHubOptions {
    /** 最大并发客户端槽位数（1..32，默认 4） */
    maxClients?: number;
    /** 单槽单向分片容量字节数（默认 1 MiB，须 4 字节对齐且 <= 1 MiB） */
    chunkCapacity?: number;
    /** 宿主虚拟端口号（可后续由 registerLocalHost 写入） */
    virtualPort?: number;
}

interface IAtomicsWaitAsyncResult {
    async: boolean;
    value: "ok" | "not-equal" | "timed-out" | Promise<"ok" | "timed-out">;
}

interface IAtomicsWithWaitAsync {
    waitAsync?: (typedArray: Int32Array, index: number, value: number, timeout?: number) => IAtomicsWaitAsyncResult;
}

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

function getWaitAsync(): IAtomicsWithWaitAsync["waitAsync"] | null {
    if (typeof Atomics !== "object") {
        return null;
    }
    const fn = (Atomics as unknown as IAtomicsWithWaitAsync).waitAsync;
    return typeof fn === "function" ? fn.bind(Atomics) : null;
}

/**
 * WASM SharedArrayBuffer 多槽共享内存 Hub。
 * 宿主创建一份 WasmSabHub 后，将 `hub.buffer` 传入 WASM Worker 挂载到 `globalThis.__rapidlinkWasmSab`，
 * 同时将 `hub` 传入 `registerLocalHost`，即可被 `@rapidlink/client` 无端口发现并直连。
 */
export class WasmSabHub {
    readonly buffer: SharedArrayBuffer;
    readonly i32: Int32Array;
    readonly u8: Uint8Array;
    readonly maxClients: number;
    readonly chunkCapacity: number;
    readonly slotStride: number;
    readonly slotStrideI32: number;

    private m_replyListeners: Set<() => void> = new Set();
    private m_waitLoopActive: boolean = false;
    private m_fallbackTimer: ReturnType<typeof setInterval> | null = null;

    private constructor(buffer: SharedArrayBuffer, maxClients: number, chunkCapacity: number) {
        this.buffer = buffer;
        this.i32 = new Int32Array(buffer);
        this.u8 = new Uint8Array(buffer);
        this.maxClients = maxClients;
        this.chunkCapacity = chunkCapacity;
        this.slotStride = WASM_SAB_SLOT_CTRL_BYTES + 2 * chunkCapacity;
        this.slotStrideI32 = this.slotStride >> 2;
    }

    /** 创建并初始化新的多槽 SharedArrayBuffer */
    static create(options: IWasmSabHubOptions = {}): WasmSabHub {
        if (typeof SharedArrayBuffer !== "function") {
            throw new Error("SharedArrayBuffer is unavailable (COOP/COEP cross-origin isolation is required)");
        }
        const maxClients = Math.min(
            WASM_SAB_MAX_CLIENTS_LIMIT,
            Math.max(1, Math.floor(options.maxClients ?? WASM_SAB_DEFAULT_MAX_CLIENTS)),
        );
        const rawChunk = Math.floor(options.chunkCapacity ?? WASM_SAB_DEFAULT_CHUNK_CAPACITY);
        const chunkCapacity = Math.min(WASM_SAB_DEFAULT_CHUNK_CAPACITY, Math.max(4096, rawChunk)) & ~3;
        const slotStride = WASM_SAB_SLOT_CTRL_BYTES + 2 * chunkCapacity;
        const buffer = new SharedArrayBuffer(WASM_SAB_HEADER_BYTES + maxClients * slotStride);
        const i32 = new Int32Array(buffer);

        Atomics.store(i32, HDR_MAGIC, WASM_SAB_MAGIC);
        Atomics.store(i32, HDR_VERSION, WASM_SAB_VERSION);
        Atomics.store(i32, HDR_MAX_CLIENTS, maxClients);
        Atomics.store(i32, HDR_CHUNK_CAPACITY, chunkCapacity);
        Atomics.store(i32, HDR_VIRTUAL_PORT, options.virtualPort ?? 0);
        return new WasmSabHub(buffer, maxClients, chunkCapacity);
    }

    /** 绑定已有 SharedArrayBuffer（例如在另一 Worker 线程中接入同一份 SAB） */
    static fromBuffer(buffer: SharedArrayBuffer): WasmSabHub {
        if (buffer.byteLength < WASM_SAB_HEADER_BYTES) {
            throw new Error("Invalid WasmSabHub buffer: too small");
        }
        const i32 = new Int32Array(buffer);
        const magic = Atomics.load(i32, HDR_MAGIC) >>> 0;
        const version = Atomics.load(i32, HDR_VERSION) >>> 0;
        const maxClients = Atomics.load(i32, HDR_MAX_CLIENTS) >>> 0;
        const chunkCapacity = Atomics.load(i32, HDR_CHUNK_CAPACITY) >>> 0;
        if (magic !== WASM_SAB_MAGIC || version !== WASM_SAB_VERSION ||
            maxClients === 0 || maxClients > WASM_SAB_MAX_CLIENTS_LIMIT || chunkCapacity === 0) {
            throw new Error("Invalid WasmSabHub header");
        }
        const slotStride = WASM_SAB_SLOT_CTRL_BYTES + 2 * chunkCapacity;
        if (buffer.byteLength < WASM_SAB_HEADER_BYTES + maxClients * slotStride) {
            throw new Error("Invalid WasmSabHub buffer: truncated slots");
        }
        return new WasmSabHub(buffer, maxClients, chunkCapacity);
    }

    virtualPort(): number { return Atomics.load(this.i32, HDR_VIRTUAL_PORT); }
    setVirtualPort(port: number): void { Atomics.store(this.i32, HDR_VIRTUAL_PORT, port | 0); }
    isClosed(): boolean { return Atomics.load(this.i32, HDR_HOST_CLOSED) !== 0; }
    slotCtrlBase(slotIndex: number): number { return WASM_SAB_HEADER_I32_COUNT + slotIndex * this.slotStrideI32; }
    slotReqByteOffset(slotIndex: number): number { return WASM_SAB_HEADER_BYTES + slotIndex * this.slotStride + WASM_SAB_SLOT_CTRL_BYTES; }
    slotRepByteOffset(slotIndex: number): number { return this.slotReqByteOffset(slotIndex) + this.chunkCapacity; }

    /**
     * 原子申请一个空闲槽位并置为 Connecting，唤醒 WASM Worker 建连。
     * 内存序约定：CAS 独占 Free -> Connecting（此时 clientId 仍为 0，Worker 不会消费），
     * 重置序列/长度后再以最后一次 Atomics.store 发布 clientId，随后 notifyWorker 唤醒。
     */
    allocateSlot(clientId: number): number {
        if (this.isClosed() || clientId <= 0) {
            return -1;
        }
        for (let i = 0; i < this.maxClients; i++) {
            const base = this.slotCtrlBase(i);
            const prev = Atomics.compareExchange(
                this.i32,
                base + SLOT_STATE,
                EWasmSabSlotState.Free,
                EWasmSabSlotState.Connecting,
            );
            if (prev === EWasmSabSlotState.Free) {
                Atomics.store(this.i32, base + SLOT_REQ_SEQ, 0);
                Atomics.store(this.i32, base + SLOT_REQ_SIZE, 0);
                Atomics.store(this.i32, base + SLOT_REP_SEQ, 0);
                Atomics.store(this.i32, base + SLOT_REP_SIZE, 0);
                Atomics.store(this.i32, base + SLOT_REP_WAITING, 0);
                Atomics.store(this.i32, base + SLOT_CLIENT_ID, clientId | 0);
                this.notifyWorker();
                return i;
            }
        }
        return -1;
    }

    /** 标记指定槽位为 Closing 并唤醒 WASM Worker 清理会话 */
    releaseSlot(slotIndex: number, clientId: number): void {
        if (slotIndex < 0 || slotIndex >= this.maxClients) {
            return;
        }
        const base = this.slotCtrlBase(slotIndex);
        if ((Atomics.load(this.i32, base + SLOT_CLIENT_ID) >>> 0) !== (clientId >>> 0)) {
            return;
        }
        const state = Atomics.load(this.i32, base + SLOT_STATE);
        if (state === EWasmSabSlotState.Connecting || state === EWasmSabSlotState.Open) {
            Atomics.store(this.i32, base + SLOT_STATE, EWasmSabSlotState.Closing);
            Atomics.notify(this.i32, base + SLOT_REP_SEQ);
            this.notifyWorker();
        }
    }

    /** 递增全局唤醒序号并按需触发 Atomics.notify 唤醒休眠中的 WASM Worker */
    notifyWorker(): void {
        Atomics.add(this.i32, HDR_WAKE_SEQ, 1);
        if (Atomics.load(this.i32, HDR_WAKE_WAITING) !== 0) {
            Atomics.notify(this.i32, HDR_WAKE_SEQ, 1);
        }
    }

    /** 关闭整个 Hub 并唤醒所有等待中的 Worker 与客户端 */
    shutdown(): void {
        Atomics.store(this.i32, HDR_HOST_CLOSED, 1);
        Atomics.add(this.i32, HDR_WAKE_SEQ, 1);
        Atomics.notify(this.i32, HDR_WAKE_SEQ);
        for (let i = 0; i < this.maxClients; i++) {
            const base = this.slotCtrlBase(i);
            Atomics.notify(this.i32, base + SLOT_REP_SEQ);
            Atomics.add(this.i32, base + SLOT_REP_NOTIFY_SEQ, 1);
            Atomics.notify(this.i32, base + SLOT_REP_NOTIFY_SEQ);
        }
        Atomics.add(this.i32, HDR_REPLY_WAKE_SEQ, 1);
        Atomics.notify(this.i32, HDR_REPLY_WAKE_SEQ);
        this.stopWaitLoop();
        this.dispatchReplyListeners();
    }

    /** 注册异步回复/槽位释放监听器（由 WasmSabChannel 内部使用） */
    addReplyListener(listener: () => void): void {
        this.m_replyListeners.add(listener);
        this.ensureWaitLoop();
    }

    removeReplyListener(listener: () => void): void {
        this.m_replyListeners.delete(listener);
        if (this.m_replyListeners.size === 0) {
            this.stopWaitLoop();
        }
    }

    private dispatchReplyListeners(): void {
        if (this.m_replyListeners.size === 0) {
            return;
        }
        for (const fn of Array.from(this.m_replyListeners)) {
            try { fn(); } catch {}
        }
    }

    private ensureWaitLoop(): void {
        if (this.m_waitLoopActive || this.isClosed()) {
            return;
        }
        const waitAsync = getWaitAsync();
        if (waitAsync !== null) {
            this.m_waitLoopActive = true;
            const pump = () => {
                if (!this.m_waitLoopActive || this.m_replyListeners.size === 0) {
                    this.m_waitLoopActive = false;
                    return;
                }
                const seen = Atomics.load(this.i32, HDR_REPLY_WAKE_SEQ);
                this.dispatchReplyListeners();
                if (!this.m_waitLoopActive || this.m_replyListeners.size === 0 || this.isClosed()) {
                    this.m_waitLoopActive = false;
                    return;
                }
                const res = waitAsync(this.i32, HDR_REPLY_WAKE_SEQ, seen);
                if (!res.async) {
                    queueMicrotask(pump);
                } else {
                    (res.value as Promise<"ok" | "timed-out">).then(pump, () => {
                        this.m_waitLoopActive = false;
                    });
                }
            };
            queueMicrotask(pump);
            return;
        }

        // 无 Atomics.waitAsync 时的轻量周期兜底
        this.m_waitLoopActive = true;
        this.m_fallbackTimer = setInterval(() => {
            if (this.m_replyListeners.size === 0 || this.isClosed()) {
                this.stopWaitLoop();
                return;
            }
            this.dispatchReplyListeners();
        }, 4);
    }

    private stopWaitLoop(): void {
        this.m_waitLoopActive = false;
        if (this.m_fallbackTimer !== null) {
            clearInterval(this.m_fallbackTimer);
            this.m_fallbackTimer = null;
        }
    }
}

/**
 * 单个客户端槽位的 SharedArrayBuffer 双向传输通道：
 * - 非阻塞异步收发（适配浏览器主线程与 Node 事件循环），大包自动按 chunkCapacity 分片排队与流式重组；
 * - 在允许 Atomics.wait 的 Worker / Node 线程中支持同步阻塞 sendSync（与桌面原生通道语义一致）。
 */
export class WasmSabChannel {
    private readonly m_hub: WasmSabHub;
    private readonly m_slotIndex: number;
    private readonly m_clientId: number;
    private readonly m_base: number;
    private readonly m_reqByteOff: number;
    private readonly m_repByteOff: number;

    private m_closed: boolean = false;
    private m_outboundChunks: Array<Uint8Array> = [];
    /** 只保留当前未完成的包头或整帧，后续分片直接写入目标位置。 */
    private m_recvBuffer: Uint8Array | null = null;
    private m_recvSize = 0;
    private m_onMsg: ((data: Uint8Array) => void) | null = null;
    private m_onClose: (() => void) | null = null;
    private readonly m_boundPump: () => void;

    constructor(hub: WasmSabHub, slotIndex: number, clientId: number) {
        this.m_hub = hub;
        this.m_slotIndex = slotIndex;
        this.m_clientId = clientId;
        this.m_base = hub.slotCtrlBase(slotIndex);
        this.m_reqByteOff = hub.slotReqByteOffset(slotIndex);
        this.m_repByteOff = hub.slotRepByteOffset(slotIndex);
        this.m_boundPump = () => this.pump();
        this.m_hub.addReplyListener(this.m_boundPump);
    }

    get clientId(): number { return this.m_clientId; }
    get slotIndex(): number { return this.m_slotIndex; }

    isOpen(): boolean {
        if (this.m_closed || this.m_hub.isClosed()) {
            return false;
        }
        const st = Atomics.load(this.m_hub.i32, this.m_base + SLOT_STATE);
        return st === EWasmSabSlotState.Connecting || st === EWasmSabSlotState.Open;
    }

    onMsg(fn: ((data: Uint8Array) => void) | null): void { this.m_onMsg = fn; }
    onClose(fn: (() => void) | null): void { this.m_onClose = fn; }

    /** 非阻塞发送：自动按 chunkCapacity 切分，槽位空闲立即直写，繁忙时入队续发 */
    send(data: Uint8Array): boolean {
        if (!this.isOpen() || data.byteLength === 0) {
            return false;
        }
        const cap = this.m_hub.chunkCapacity;
        if (data.byteLength <= cap) {
            if (this.m_outboundChunks.length === 0 && this.tryWriteRequestChunk(data)) {
                return true;
            }
            this.m_outboundChunks.push(data.slice());
            this.flushOutbound();
            return true;
        }

        for (let offset = 0; offset < data.byteLength; offset += cap) {
            this.m_outboundChunks.push(data.slice(offset, Math.min(data.byteLength, offset + cap)));
        }
        this.flushOutbound();
        return true;
    }

    /**
     * 同步阻塞发送并等待匹配 Response（仅在允许 Atomics.wait 的 Worker / Node 线程中可用）。
     * 等待期间收到其它入站帧会自动派发给 onMsg，避免双向同步互等死锁；配合 SLOT_REP_WAITING 实现按需唤醒。
     */
    sendSync(data: Uint8Array, timeoutMs: number = 30000): Uint8Array | null {
        if (!supportsAtomicsSyncWait() || !this.isOpen() || data.byteLength === 0) {
            return null;
        }
        const expectedId = envelopePayloadId(data);
        const expectedSeq = envelopePayloadSeq(data);
        if (expectedId === 0 || !this.send(data)) {
            return null;
        }

        const deadline = Date.now() + timeoutMs;
        let done = false;
        let matchedReply: Uint8Array | null = null;
        const deferredFrames: Array<Uint8Array> = [];
        const originalHandler = this.m_onMsg;

        this.m_onMsg = (frame: Uint8Array) => {
            if (!done && envelopePayloadId(frame) === expectedId) {
                const type = envelopePayloadType(frame);
                const seq = envelopePayloadSeq(frame);
                if (type === EnvelopeType.Response && seq === expectedSeq) {
                    done = true;
                    matchedReply = frame;
                    return;
                }
                if (type === EnvelopeType.Cancel && (seq === 0 || seq === expectedSeq)) {
                    done = true;
                    return;
                }
            }
            if (originalHandler !== null) {
                originalHandler(frame);
            } else {
                deferredFrames.push(frame);
            }
        };

        try {
            while (!done && this.isOpen()) {
                this.flushOutbound();
                const received = this.drainReplySlot();
                if (done) {
                    break;
                }
                if (received || this.m_outboundChunks.length > 0) {
                    if (this.m_outboundChunks.length > 0 && Atomics.load(this.m_hub.i32, this.m_base + SLOT_REQ_SEQ) !== 0) {
                        const remain = deadline - Date.now();
                        if (remain <= 0) break;
                        Atomics.wait(this.m_hub.i32, this.m_base + SLOT_REQ_SEQ, 1, Math.min(remain, 5));
                    }
                    continue;
                }

                const remain = deadline - Date.now();
                if (remain <= 0) break;

                // Dekker 门控：先读取 repNotifySeq，置位 SLOT_REP_WAITING=1 后复查，防丢失唤醒
                const seen = Atomics.load(this.m_hub.i32, this.m_base + SLOT_REP_NOTIFY_SEQ);
                Atomics.store(this.m_hub.i32, this.m_base + SLOT_REP_WAITING, 1);
                if (Atomics.load(this.m_hub.i32, this.m_base + SLOT_REP_SEQ) === 0 &&
                    Atomics.load(this.m_hub.i32, this.m_base + SLOT_REP_NOTIFY_SEQ) === seen &&
                    this.isOpen()) {
                    Atomics.wait(this.m_hub.i32, this.m_base + SLOT_REP_NOTIFY_SEQ, seen, Math.min(remain, 50));
                }
                Atomics.store(this.m_hub.i32, this.m_base + SLOT_REP_WAITING, 0);
            }
        } finally {
            Atomics.store(this.m_hub.i32, this.m_base + SLOT_REP_WAITING, 0);
            this.m_onMsg = this.m_closed ? null : originalHandler;
        }

        for (const frame of deferredFrames) {
            this.m_onMsg?.(frame);
        }
        return matchedReply;
    }

    /** 主动关闭通道并释放底层槽位 */
    close(): void {
        if (this.m_closed) {
            return;
        }
        this.m_closed = true;
        this.m_outboundChunks.length = 0;
        this.m_recvBuffer = null;
        this.m_recvSize = 0;
        this.m_hub.removeReplyListener(this.m_boundPump);
        this.m_hub.releaseSlot(this.m_slotIndex, this.m_clientId);
        const onClose = this.m_onClose;
        this.m_onClose = null;
        this.m_onMsg = null;
        onClose?.();
    }

    /** 驱动一次收发泵 */
    pump(): void {
        if (this.m_closed) {
            return;
        }
        if (!this.isOpen()) {
            this.close();
            return;
        }
        this.flushOutbound();
        while (this.drainReplySlot()) {
            if (this.m_closed) return;
            this.flushOutbound();
        }
        if (!this.isOpen()) {
            this.close();
        }
    }

    private tryWriteRequestChunk(chunk: Uint8Array): boolean {
        if (Atomics.load(this.m_hub.i32, this.m_base + SLOT_REQ_SEQ) !== 0) {
            return false;
        }
        this.m_hub.u8.set(chunk, this.m_reqByteOff);
        Atomics.store(this.m_hub.i32, this.m_base + SLOT_REQ_SIZE, chunk.byteLength | 0);
        Atomics.store(this.m_hub.i32, this.m_base + SLOT_REQ_SEQ, 1);
        this.m_hub.notifyWorker();
        return true;
    }

    private flushOutbound(): void {
        while (this.m_outboundChunks.length > 0 && this.isOpen()) {
            if (!this.tryWriteRequestChunk(this.m_outboundChunks[0])) {
                break;
            }
            this.m_outboundChunks.shift();
        }
    }

    /** 尝试消费一次 reply 槽并完成流式拆包；消费到分片返回 true */
    private drainReplySlot(): boolean {
        if (Atomics.load(this.m_hub.i32, this.m_base + SLOT_REP_SEQ) === 0) {
            return false;
        }
        const len = Atomics.load(this.m_hub.i32, this.m_base + SLOT_REP_SIZE) >>> 0;
        if (len === 0 || len > this.m_hub.chunkCapacity) {
            Atomics.store(this.m_hub.i32, this.m_base + SLOT_REP_SEQ, 0);
            Atomics.notify(this.m_hub.i32, this.m_base + SLOT_REP_SEQ, 1);
            return false;
        }

        // 先完整拷贝再立刻归还槽位并通知 Worker，避免阻塞后续待发队列与大包分片
        const chunk = new Uint8Array(len);
        chunk.set(this.m_hub.u8.subarray(this.m_repByteOff, this.m_repByteOff + len));
        Atomics.store(this.m_hub.i32, this.m_base + SLOT_REP_SEQ, 0);
        Atomics.notify(this.m_hub.i32, this.m_base + SLOT_REP_SEQ, 1);
        this.m_hub.notifyWorker();

        this.dispatchChunk(chunk);
        return true;
    }

    /** 流式 Envelope 拆帧与跨槽重组（与 C++ FSharedMemoryServer::dispatchChunk 对称） */
    private dispatchChunk(chunk: Uint8Array): void {
        let offset = 0;
        const headerSize = envelopeHeaderSize();
        let frames: Uint8Array[] | undefined;
        while (offset < chunk.byteLength) {
            if (this.m_recvBuffer === null) {
                const frameLen = this.peekFrameLength(chunk, offset);
                if (frameLen < 0) break;
                if (offset === 0 && frameLen === chunk.byteLength) {
                    this.m_onMsg?.(chunk);
                    return;
                }
                // 包头不完整时只暂存包头。已知总长度时整帧只分配一次。
                this.m_recvBuffer = new Uint8Array(frameLen || headerSize);
            }
            const buffer = this.m_recvBuffer;
            const count = Math.min(buffer.length - this.m_recvSize, chunk.length - offset);
            buffer.set(chunk.subarray(offset, offset + count), this.m_recvSize);
            offset += count;
            this.m_recvSize += count;
            if (this.m_recvSize < buffer.length) break;

            this.m_recvBuffer = null;
            this.m_recvSize = 0;
            if (buffer.length === headerSize) {
                const frameLen = this.peekFrameLength(buffer, 0);
                if (frameLen <= 0) break;
                if (frameLen > headerSize) {
                    this.m_recvBuffer = new Uint8Array(frameLen);
                    this.m_recvBuffer.set(buffer);
                    this.m_recvSize = headerSize;
                    continue;
                }
            }
            if (offset === chunk.length && frames === undefined) {
                this.m_onMsg?.(buffer);
                return;
            }
            (frames ??= []).push(buffer);
        }
        // 先保存尾部半帧再派发，支持回调内重入收包。
        if (frames !== undefined) {
            for (const frame of frames) {
                if (this.m_closed) return;
                this.m_onMsg?.(frame);
            }
        }
    }

    /** 返回完整信封字节长度；数据不足返回 0；非法包头返回 -1 */
    private peekFrameLength(buf: Uint8Array, offset: number): number {
        const slice = offset === 0 ? buf : buf.subarray(offset);
        if (slice.byteLength < 4) return 0;
        const headerSize = envelopeHeaderSize(envelopePayloadVersion(slice));
        if (headerSize === 0) return -1;
        if (slice.byteLength < headerSize) return 0;
        const total = headerSize + envelopePayloadLen(slice);
        return total > 0 && total <= WASM_SAB_MAX_MESSAGE_BYTES ? total : -1;
    }
}
