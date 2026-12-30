import { checkVirtualPort, EWasmSabSlotState, WASM_SAB_PROTOCOL as P } from "./wasm-sab.protocol";

/** 创建共享内存 Hub 时确定槽位数量和容量，双方按同一布局计算偏移。 */
export interface IWasmSabHubOptions {
    /** 最大并发客户端槽位数（1..32，默认 4） */
    maxClients?: number;
    /** 单槽单向分片容量字节数（默认 1 MiB，须 4 字节对齐且 <= 1 MiB） */
    chunkCapacity?: number;
    /** 65536..2147483647 的整数，省略时等待 registerLocalHost 分配。 */
    virtualPort?: number;
}

interface IAtomicsWaitAsyncResult {
    async: boolean;
    value: "ok" | "not-equal" | "timed-out" | Promise<"ok" | "timed-out">;
}

interface IAtomicsWithWaitAsync {
    waitAsync?: (typedArray: Int32Array, index: number, value: number, timeout?: number) => IAtomicsWaitAsyncResult;
}

/** 检查当前环境是否支持非阻塞原子等待，缺少该接口时改用定时检查。 */
function getWaitAsync(): NonNullable<IAtomicsWithWaitAsync["waitAsync"]> | null {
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
    /** 交给宿主 Worker 的共享存储，包含公共头和每个客户端的双向槽位。 */
    readonly buffer: SharedArrayBuffer;
    /** 用于原子操作的控制字视图，索引单位为 32 位整数。 */
    readonly i32: Int32Array;
    /** 用于复制帧数据的字节视图，偏移以字节为单位。 */
    readonly u8: Uint8Array;
    /** 可同时占用独立槽位的客户端数。 */
    readonly maxClients: number;
    /** 每个方向可一次写入的最大分片字节数，较大的消息分片传输。 */
    readonly chunkCapacity: number;
    /** 一个槽位的总字节数，包含控制区和两块数据区。 */
    readonly slotStride: number;
    /** 同一槽位跨度换算为 Int32Array 的索引单位。 */
    readonly slotStrideI32: number;

    /** 所有连接共用一次唤醒，监听器各自检查所属槽位是否有可读数据。 */
    private m_replyListeners: Set<() => void> = new Set();
    private m_waitLoopActive: boolean = false;
    private m_fallbackTimer: ReturnType<typeof setInterval> | null = null;

    private constructor(buffer: SharedArrayBuffer, maxClients: number, chunkCapacity: number) {
        this.buffer = buffer;
        this.i32 = new Int32Array(buffer);
        this.u8 = new Uint8Array(buffer);
        this.maxClients = maxClients;
        this.chunkCapacity = chunkCapacity;
        this.slotStride = P.SLOT_CTRL_BYTES + 2 * chunkCapacity;
        this.slotStrideI32 = this.slotStride >> 2;
    }

    /** 创建并初始化新的多槽 SharedArrayBuffer */
    static create(options: IWasmSabHubOptions = {}): WasmSabHub {
        if (options.virtualPort !== undefined) {
            checkVirtualPort(options.virtualPort);
        }
        if (typeof SharedArrayBuffer !== "function") {
            throw new Error("SharedArrayBuffer is unavailable (COOP/COEP cross-origin isolation is required)");
        }
        const maxClients = Math.min(
            P.MAX_CLIENTS_LIMIT,
            Math.max(1, Math.floor(options.maxClients ?? P.DEFAULT_MAX_CLIENTS)),
        );
        const rawChunk = Math.floor(options.chunkCapacity ?? P.DEFAULT_CHUNK_CAPACITY);
        const chunkCapacity = Math.min(P.DEFAULT_CHUNK_CAPACITY, Math.max(4096, rawChunk)) & ~3;
        const slotStride = P.SLOT_CTRL_BYTES + 2 * chunkCapacity;
        const buffer = new SharedArrayBuffer(P.HEADER_BYTES + maxClients * slotStride);
        const i32 = new Int32Array(buffer);

        Atomics.store(i32, P.HDR_MAGIC, P.MAGIC);
        Atomics.store(i32, P.HDR_VERSION, P.VERSION);
        Atomics.store(i32, P.HDR_MAX_CLIENTS, maxClients);
        Atomics.store(i32, P.HDR_CHUNK_CAPACITY, chunkCapacity);
        Atomics.store(i32, P.HDR_VIRTUAL_PORT, options.virtualPort ?? 0);
        return new WasmSabHub(buffer, maxClients, chunkCapacity);
    }

    /** 绑定已有 SharedArrayBuffer（例如在另一 Worker 线程中接入同一份 SAB） */
    static fromBuffer(buffer: SharedArrayBuffer): WasmSabHub {
        if (buffer.byteLength < P.HEADER_BYTES) {
            throw new Error("Invalid WasmSabHub buffer: too small");
        }
        const i32 = new Int32Array(buffer);
        const magic = Atomics.load(i32, P.HDR_MAGIC) >>> 0;
        const version = Atomics.load(i32, P.HDR_VERSION) >>> 0;
        const maxClients = Atomics.load(i32, P.HDR_MAX_CLIENTS) >>> 0;
        const chunkCapacity = Atomics.load(i32, P.HDR_CHUNK_CAPACITY) >>> 0;
        if (magic !== P.MAGIC || version !== P.VERSION ||
            maxClients === 0 || maxClients > P.MAX_CLIENTS_LIMIT || chunkCapacity === 0) {
            throw new Error("Invalid WasmSabHub header");
        }
        const slotStride = P.SLOT_CTRL_BYTES + 2 * chunkCapacity;
        if (buffer.byteLength < P.HEADER_BYTES + maxClients * slotStride) {
            throw new Error("Invalid WasmSabHub buffer: truncated slots");
        }
        return new WasmSabHub(buffer, maxClients, chunkCapacity);
    }

    /** 读取共享头中的本地宿主端口，尚未分配时为 0。 */
    virtualPort(): number { return Atomics.load(this.i32, P.HDR_VIRTUAL_PORT); }
    /** 将注册表确定的虚拟端口写回共享头，供 Worker 读取。 */
    setVirtualPort(port: number): void {
        checkVirtualPort(port);
        Atomics.store(this.i32, P.HDR_VIRTUAL_PORT, port);
    }
    /** 查询宿主是否已在共享头中发布关闭状态。 */
    isClosed(): boolean { return Atomics.load(this.i32, P.HDR_HOST_CLOSED) !== 0; }
    /** 返回该槽控制区在 i32 中的起始索引。 */
    slotCtrlBase(slotIndex: number): number { return P.HEADER_I32_COUNT + slotIndex * this.slotStrideI32; }
    /** 返回客户端写入请求时使用的字节偏移。 */
    slotReqByteOffset(slotIndex: number): number { return P.HEADER_BYTES + slotIndex * this.slotStride + P.SLOT_CTRL_BYTES; }
    /** 返回客户端读取回复时使用的字节偏移。 */
    slotRepByteOffset(slotIndex: number): number { return this.slotReqByteOffset(slotIndex) + this.chunkCapacity; }

    /** 利用共享头的预留字段分配编号，同一 Hub 的不同 Worker 不会重复取号。 */
    reserveClientId(after: number): number {
        for (;;) {
            const last = Atomics.load(this.i32, P.HDR_LAST_CLIENT_ID);
            const id = Math.max(last, after) + 1;
            if (id > 0x7fffffff) {
                return 0;
            }
            if (Atomics.compareExchange(this.i32, P.HDR_LAST_CLIENT_ID, last, id) === last) {
                return id;
            }
        }
    }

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
                base + P.SLOT_STATE,
                EWasmSabSlotState.Free,
                EWasmSabSlotState.Connecting,
            );
            if (prev === EWasmSabSlotState.Free) {
                Atomics.store(this.i32, base + P.SLOT_REQ_SEQ, 0);
                Atomics.store(this.i32, base + P.SLOT_REQ_SIZE, 0);
                Atomics.store(this.i32, base + P.SLOT_REP_SEQ, 0);
                Atomics.store(this.i32, base + P.SLOT_REP_SIZE, 0);
                Atomics.store(this.i32, base + P.SLOT_REP_WAITING, 0);
                Atomics.store(this.i32, base + P.SLOT_CLIENT_ID, clientId | 0);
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
        for (;;) {
            const state = Atomics.load(this.i32, base + P.SLOT_STATE);
            if (state !== EWasmSabSlotState.Connecting && state !== EWasmSabSlotState.Open) {
                return;
            }
            if ((Atomics.load(this.i32, base + P.SLOT_CLIENT_ID) >>> 0) !== (clientId >>> 0)) {
                return;
            }
            if (Atomics.compareExchange(this.i32, base + P.SLOT_STATE, state, EWasmSabSlotState.Closing) !== state) {
                continue;
            }
            Atomics.notify(this.i32, base + P.SLOT_REP_SEQ);
            this.notifyWorker();
            return;
        }
    }

    /** 递增全局唤醒序号并按需触发 Atomics.notify 唤醒休眠中的 WASM Worker */
    notifyWorker(): void {
        Atomics.add(this.i32, P.HDR_WAKE_SEQ, 1);
        if (Atomics.load(this.i32, P.HDR_WAKE_WAITING) !== 0) {
            Atomics.notify(this.i32, P.HDR_WAKE_SEQ, 1);
        }
    }

    /** 关闭整个 Hub 并唤醒所有等待中的 Worker 与客户端 */
    shutdown(): void {
        Atomics.store(this.i32, P.HDR_HOST_CLOSED, 1);
        Atomics.add(this.i32, P.HDR_WAKE_SEQ, 1);
        Atomics.notify(this.i32, P.HDR_WAKE_SEQ);
        for (let i = 0; i < this.maxClients; i++) {
            const base = this.slotCtrlBase(i);
            Atomics.notify(this.i32, base + P.SLOT_REP_SEQ);
            Atomics.add(this.i32, base + P.SLOT_REP_NOTIFY_SEQ, 1);
            Atomics.notify(this.i32, base + P.SLOT_REP_NOTIFY_SEQ);
        }
        Atomics.add(this.i32, P.HDR_REPLY_WAKE_SEQ, 1);
        Atomics.notify(this.i32, P.HDR_REPLY_WAKE_SEQ);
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

    /** 整个 Hub 共用一个异步等待循环，避免每个槽位分别轮询。 */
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
                // 先读唤醒序号再扫描槽位。扫描中若又有写入，waitAsync 会发现序号已变化并立即返回。
                const seen = Atomics.load(this.i32, P.HDR_REPLY_WAKE_SEQ);
                this.dispatchReplyListeners();
                if (!this.m_waitLoopActive || this.m_replyListeners.size === 0 || this.isClosed()) {
                    this.m_waitLoopActive = false;
                    return;
                }
                const res = waitAsync(this.i32, P.HDR_REPLY_WAKE_SEQ, seen);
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
