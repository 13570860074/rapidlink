import {
    envelopeHeaderSize,
    envelopePayloadLen,
    envelopePayloadVersion,
} from "@rapidlink/envelope";
import { SyncReplyWait } from "../sync-reply";

import { EWasmSabSlotState, WASM_SAB_PROTOCOL as P, supportsAtomicsSyncWait } from "./wasm-sab.protocol";
import type { WasmSabHub } from "./wasm-sab.hub";

/**
 * 单个客户端槽位的 SharedArrayBuffer 双向传输通道：
 * - 非阻塞异步收发（适配浏览器主线程与 Node 事件循环），大包自动按 chunkCapacity 分片排队与流式重组；
 * - 在允许 Atomics.wait 的 Worker / Node 线程中支持同步阻塞 sendSync（与桌面原生通道语义一致）。
 */
export class WasmSabChannel {
    private readonly m_hub: WasmSabHub;
    private readonly m_slotIndex: number;
    private readonly m_clientId: number;
    /** 当前槽位控制区的起始索引，单位为 Int32 元素。 */
    private readonly m_base: number;
    private readonly m_reqByteOff: number;
    private readonly m_repByteOff: number;

    private m_closed: boolean = false;
    /** 等待请求槽腾空的分片，保持原始发送顺序。 */
    private m_outboundChunks: Array<Uint8Array> = [];
    /** 只保留当前未完成的包头或整帧，后续分片直接写入目标位置。 */
    private m_recvBuffer: Uint8Array | null = null;
    private m_recvSize = 0;
    /** 同一槽拆出的完整帧由所有重入层共享，先消费旧帧再读取新槽。 */
    private readonly m_readyFrames: Uint8Array[] = [];
    private m_readyIndex = 0;
    /** 本通道最内层的同步等待，父层可通过 parent 找回。 */
    private m_syncWait: SyncReplyWait | null = null;
    private m_onMsg: ((data: Uint8Array) => void) | null = null;
    private m_onClose: (() => void) | null = null;
    private readonly m_boundPump: () => void;

    /** 将一条客户端连接绑定到 Hub 分配的槽位，缓存控制区和双向数据区的偏移。 */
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

    /** 返回本次绑定的客户端 ID，区别于会被复用的物理槽位号。 */
    get clientId(): number { return this.m_clientId; }
    /** 返回当前通道占用的 Hub 槽位下标。 */
    get slotIndex(): number { return this.m_slotIndex; }

    /** 同时检查本地状态、宿主状态和共享槽的归属，防止旧通道访问复用的槽位。 */
    isOpen(): boolean {
        if (this.m_closed || this.m_hub.isClosed()) {
            return false;
        }
        const st = Atomics.load(this.m_hub.i32, this.m_base + P.SLOT_STATE);
        return (st === EWasmSabSlotState.Connecting || st === EWasmSabSlotState.Open) &&
            (Atomics.load(this.m_hub.i32, this.m_base + P.SLOT_CLIENT_ID) >>> 0) === this.m_clientId;
    }

    onMsg(fn: ((data: Uint8Array) => void) | null): void { this.m_onMsg = fn; }
    onClose(fn: (() => void) | null): void { this.m_onClose = fn; }

    /** 非阻塞发送：自动按 chunkCapacity 切分，槽位空闲立即直写，繁忙时入队续发 */
    send(data: Uint8Array): boolean {
        if (!this.isOpen() || data.byteLength === 0) {
            return false;
        }
        this.m_syncWait?.onSend(data);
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
     * 同步调用无总超时，定期唤醒以推进分片收发，直到收到匹配的回复、取消或通道关闭。
     * 等待期间收到其它入站帧会自动派发给 onMsg，避免双向同步互等死锁；配合 P.SLOT_REP_WAITING 实现按需唤醒。
     */
    sendSync(data: Uint8Array): Uint8Array | null {
        if (!supportsAtomicsSyncWait() || !this.isOpen() || data.byteLength === 0) {
            return null;
        }
        const wait = SyncReplyWait.create(data, this.m_syncWait);
        if (!wait || !this.send(data)) {
            return null;
        }

        this.m_syncWait = wait;
        try {
            while (wait.result === undefined && this.isOpen()) {
                this.flushOutbound();
                const received = this.drainReplySlot();
                if (wait.result !== undefined) {
                    break;
                }
                if (received || this.m_outboundChunks.length > 0) {
                    if (this.m_outboundChunks.length > 0 && Atomics.load(this.m_hub.i32, this.m_base + P.SLOT_REQ_SEQ) !== 0) {
                        Atomics.wait(this.m_hub.i32, this.m_base + P.SLOT_REQ_SEQ, 1, 5);
                    }
                    continue;
                }

                // Dekker 门控：先读取 repNotifySeq，置位 P.SLOT_REP_WAITING=1 后复查，防丢失唤醒
                const seen = Atomics.load(this.m_hub.i32, this.m_base + P.SLOT_REP_NOTIFY_SEQ);
                Atomics.store(this.m_hub.i32, this.m_base + P.SLOT_REP_WAITING, 1);
                if (Atomics.load(this.m_hub.i32, this.m_base + P.SLOT_REP_SEQ) === 0 &&
                    Atomics.load(this.m_hub.i32, this.m_base + P.SLOT_REP_NOTIFY_SEQ) === seen &&
                    this.isOpen()) {
                    Atomics.wait(this.m_hub.i32, this.m_base + P.SLOT_REP_NOTIFY_SEQ, seen, 50);
                }
                this.clearReplyWaiting();
            }
        } finally {
            this.clearReplyWaiting();
            this.m_syncWait = wait.parent;
        }
        return wait.result ?? null;
    }

    /** 先尝试交付同步等待，其他帧继续派发给通道监听器。 */
    private deliverFrame(frame: Uint8Array): void {
        if (!this.m_syncWait?.accept(frame)) {
            this.m_onMsg?.(frame);
        }
    }

    private clearReplyWaiting(): void {
        if ((Atomics.load(this.m_hub.i32, this.m_base + P.SLOT_CLIENT_ID) >>> 0) === this.m_clientId) {
            Atomics.store(this.m_hub.i32, this.m_base + P.SLOT_REP_WAITING, 0);
        }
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
        this.m_readyFrames.length = 0;
        this.m_readyIndex = 0;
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
        while (this.isOpen() && this.drainReplySlot()) {
            if (this.m_closed) {
                return;
            }
            this.flushOutbound();
        }
        if (!this.isOpen()) {
            this.close();
        }
    }

    /** 仅在请求槽空闲时写入。先复制数据和长度，最后通过原子序号发布给 Worker。 */
    private tryWriteRequestChunk(chunk: Uint8Array): boolean {
        if (Atomics.load(this.m_hub.i32, this.m_base + P.SLOT_REQ_SEQ) !== 0) {
            return false;
        }
        this.m_hub.u8.set(chunk, this.m_reqByteOff);
        Atomics.store(this.m_hub.i32, this.m_base + P.SLOT_REQ_SIZE, chunk.byteLength | 0);
        Atomics.store(this.m_hub.i32, this.m_base + P.SLOT_REQ_SEQ, 1);
        this.m_hub.notifyWorker();
        return true;
    }

    /** 请求槽仍忙时保留队首分片，等下一次处理通道时继续发送。 */
    private flushOutbound(): void {
        while (this.m_outboundChunks.length > 0 && this.isOpen()) {
            if (!this.tryWriteRequestChunk(this.m_outboundChunks[0])) {
                break;
            }
            this.m_outboundChunks.shift();
        }
    }

    /** 在回调前推进游标，重入的 pump / sendSync 从下一帧继续。 */
    private drainReadyFrames(): void {
        while (this.m_readyIndex < this.m_readyFrames.length) {
            const frame = this.m_readyFrames[this.m_readyIndex++];
            if (this.m_readyIndex === this.m_readyFrames.length) {
                this.m_readyFrames.length = 0;
                this.m_readyIndex = 0;
            }
            this.deliverFrame(frame);
        }
    }

    /** 先派发上一轮的剩余帧，再尝试消费一次 reply 槽。 */
    private drainReplySlot(): boolean {
        if (this.m_readyFrames.length > 0) {
            this.drainReadyFrames();
            return true;
        }
        if (Atomics.load(this.m_hub.i32, this.m_base + P.SLOT_REP_SEQ) === 0) {
            return false;
        }
        const len = Atomics.load(this.m_hub.i32, this.m_base + P.SLOT_REP_SIZE) >>> 0;
        if (len === 0 || len > this.m_hub.chunkCapacity) {
            Atomics.store(this.m_hub.i32, this.m_base + P.SLOT_REP_SEQ, 0);
            Atomics.notify(this.m_hub.i32, this.m_base + P.SLOT_REP_SEQ, 1);
            this.close();
            return false;
        }

        // 先完整拷贝再立刻归还槽位并通知 Worker，避免阻塞后续待发队列与大包分片
        const chunk = new Uint8Array(len);
        chunk.set(this.m_hub.u8.subarray(this.m_repByteOff, this.m_repByteOff + len));
        Atomics.store(this.m_hub.i32, this.m_base + P.SLOT_REP_SEQ, 0);
        Atomics.notify(this.m_hub.i32, this.m_base + P.SLOT_REP_SEQ, 1);
        this.m_hub.notifyWorker();

        this.dispatchChunk(chunk);
        return true;
    }

    /** 流式 Envelope 拆帧与跨槽重组（与 C++ FSharedMemoryServer::dispatchChunk 对称） */
    private dispatchChunk(chunk: Uint8Array): void {
        let offset = 0;
        while (offset < chunk.byteLength) {
            if (this.m_recvBuffer === null) {
                const frameLen = this.peekFrameLength(chunk, offset);
                if (frameLen < 0) {
                    this.close();
                    return;
                }
                if (offset === 0 && frameLen === chunk.byteLength) {
                    this.deliverFrame(chunk);
                    return;
                }
                // 包头不完整时只暂存包头。已知总长度时整帧只分配一次。
                this.m_recvBuffer = new Uint8Array(frameLen || 4);
            }
            const buffer = this.m_recvBuffer;
            const count = Math.min(buffer.length - this.m_recvSize, chunk.length - offset);
            buffer.set(chunk.subarray(offset, offset + count), this.m_recvSize);
            offset += count;
            this.m_recvSize += count;
            if (this.m_recvSize < buffer.length) {
                break;
            }

            this.m_recvBuffer = null;
            this.m_recvSize = 0;
            // 版本前缀也可能跨槽。先补齐对应版本的包头，再按声明长度补齐 payload。
            const version = envelopePayloadVersion(buffer);
            const headerSize = version && envelopeHeaderSize(version);
            if (!headerSize) {
                this.close();
                return;
            }
            if (buffer.length <= headerSize) {
                const target = buffer.length < headerSize ? headerSize : this.peekFrameLength(buffer, 0);
                if (target <= 0) {
                    this.close();
                    return;
                }
                if (target > buffer.length) {
                    this.m_recvBuffer = new Uint8Array(target);
                    this.m_recvBuffer.set(buffer);
                    this.m_recvSize = buffer.length;
                    continue;
                }
            }
            if (offset === chunk.length && this.m_readyFrames.length === 0) {
                this.deliverFrame(buffer);
                return;
            }
            this.m_readyFrames.push(buffer);
        }
        // 先保存尾部半帧再派发，支持回调内重入收包。
        this.drainReadyFrames();
    }

    /** 返回完整信封字节长度；数据不足返回 0；非法包头返回 -1 */
    private peekFrameLength(buf: Uint8Array, offset: number): number {
        const slice = offset === 0 ? buf : buf.subarray(offset);
        if (slice.byteLength < 4) {
            return 0;
        }
        const version = envelopePayloadVersion(slice);
        const headerSize = version && envelopeHeaderSize(version);
        if (headerSize === 0) {
            return -1;
        }
        if (slice.byteLength < headerSize) {
            return 0;
        }
        const total = headerSize + envelopePayloadLen(slice);
        return total > 0 && total <= P.MAX_MESSAGE_BYTES ? total : -1;
    }
}
