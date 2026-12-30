import { MAX_WIRE_FRAME_BYTES } from "@/wire-limits";
import {
    EnvelopeCtrl,
    EnvelopeType,
    envelopeHeaderSize,
    envelopePayloadCtrl,
    envelopePayloadLen,
    envelopePayloadType,
    envelopePayloadVersion,
} from "@rapidlink/envelope";
import { SyncReplyWait } from "../sync-reply";

const WHEEL_ROUTE_PATH = "/.rapidlink/v1/wheel";
const BINARY_TEXT_MIME = "text/plain; charset=x-user-defined";
/** 对应宿主的 HTTP 请求体限制，按完整信封的字节数累计。 */
const MAX_UPLOAD_BYTES = MAX_WIRE_FRAME_BYTES;

/** 同步 XHR 通过文本传递二进制数据，逐字符还原原始字节。 */
function decodeBinaryText(text: string): Uint8Array {
    const len = text.length;
    const out = new Uint8Array(len);
    for (let i = 0; i < len; i++) {
        out[i] = text.charCodeAt(i) & 0xff;
    }
    return out;
}

/** 按入队顺序取出一批完整信封。单帧直接使用入队时的副本。 */
function takeUploadBatch(frames: Array<Uint8Array>): Uint8Array | null {
    if (frames.length === 0) {
        return null;
    }
    let count = 1;
    let total = frames[0].byteLength;
    while (count < frames.length && total + frames[count].byteLength <= MAX_UPLOAD_BYTES) {
        total += frames[count++].byteLength;
    }
    if (count === 1) {
        return frames.shift()!;
    }
    const merged = new Uint8Array(total);
    let offset = 0;
    for (let i = 0; i < count; i++) {
        merged.set(frames[i], offset);
        offset += frames[i].byteLength;
    }
    frames.splice(0, count);
    return merged;
}

/** 按每帧的包头和载荷长度拆开 HTTP 下行批次，保留同批中其他等待层需要的帧。 */
function splitEnvelopeBatch(batch: Uint8Array, outQueue: Array<Uint8Array>): boolean {
    let offset = 0;
    const total = batch.byteLength;
    while (offset < total) {
        const remain = total - offset;
        if (remain < envelopeHeaderSize()) {
            return false;
        }
        const slice = batch.subarray(offset);
        const version = envelopePayloadVersion(slice);
        const headerSize = envelopeHeaderSize(version);
        if (headerSize === 0 || remain < headerSize) {
            return false;
        }
        const payloadLen = envelopePayloadLen(slice);
        const frameLen = headerSize + payloadLen;
        if (frameLen > remain) {
            return false;
        }
        outQueue.push(batch.subarray(offset, offset + frameLen));
        offset += frameLen;
    }
    return true;
}

/**
 * 浏览器同步 HTTP 长轮询客户端（与宿主 FHttpWheelServer 对称，独立隔离于 WebSocket 通道）：
 * - 平时不介入异步消息收发；
 * - 调用 sendSync 时通过同步 XMLHttpRequest 驱动单次、反向（Host -> Browser）与任意层嵌套双向同步调用；
 * - 同步栈清空后自动退回常规 WebSocket 通道。
 */
export class HttpWheelClient {
    private readonly m_wheelUrl: string;
    private readonly m_clientIdHeader: string;

    private m_closed: boolean = false;
    /** 每次嵌套请求保存父层，只有最外层返回时才结束 HTTP 轮询。 */
    private m_syncWait: SyncReplyWait | null = null;
    /** 已向宿主发起轮询，退出最外层前需要发送 Reset 恢复 WebSocket 下行。 */
    private m_needsReset: boolean = false;
    private m_drainScheduled: boolean = false;
    /** 反调期间产生的回复也放入下一次上传批次，按入队顺序发送。 */
    private readonly m_pendingUpload: Array<Uint8Array> = [];
    /** 各重入层共享已拆出的帧，进入下次阻塞请求前优先处理队列。 */
    private readonly m_inboundQueue: Array<Uint8Array> = [];
    private m_inboundHandler: ((frame: Uint8Array) => void) | null = null;

    constructor(
        port: number,
        remoteClientId: number,
        private readonly m_fallbackSend: (frame: Uint8Array) => void,
        private readonly m_closeChannel: () => void,
    ) {
        const scheme = "ht" + "tp:";
        this.m_wheelUrl = `${scheme}//127.0.0.1:${port}${WHEEL_ROUTE_PATH}`;
        this.m_clientIdHeader = String(remoteClientId >>> 0);
    }

    /** 绑定基础入站帧派发器（与 WebSocket 入站事件源共享同一回调出口） */
    setInboundHandler(handler: ((frame: Uint8Array) => void) | null): void {
        this.m_inboundHandler = handler;
    }

    /** 当前连接是否正处于同步阻塞轮询栈中 */
    isSyncActive(): boolean {
        return !this.m_closed && this.m_syncWait !== null;
    }

    /** 关闭同步轮询客户端并清空暂存队列 */
    close(): void {
        this.m_closed = true;
        this.m_pendingUpload.length = 0;
        this.m_inboundQueue.length = 0;
        this.m_inboundHandler = null;
    }

    /**
     * 在同步阻塞栈激活期间接管上行消息（如反向同步请求回复、单向通知或取消帧），
     * 立即深拷贝避免上层复用发送缓冲区被重入覆盖，并随下一轮同步 XHR 捎带发出。
     */
    enqueueOutbound(data: Uint8Array): boolean {
        if (this.m_closed || data.byteLength === 0 || data.byteLength > MAX_UPLOAD_BYTES) {
            return false;
        }
        /** sendSync 单独入队。这里携带 ExpectReply 的异步请求可能晚于最外层同步调用完成。 */
        if ((envelopePayloadCtrl(data) & EnvelopeCtrl.ExpectReply) !== 0) {
            const type = envelopePayloadType(data);
            if (type === EnvelopeType.Request || type === EnvelopeType.Stream || type === EnvelopeType.Event) {
                this.m_needsReset = true;
            }
        }
        this.m_pendingUpload.push(data.slice());
        this.m_syncWait?.onSend(data);
        return true;
    }

    /** 同步请求期间持续处理反调及回复，嵌套调用受任务层统一深度限制。 */
    sendSync(data: Uint8Array): Uint8Array | null {
        if (this.m_closed || typeof XMLHttpRequest !== "function" || data.byteLength < envelopeHeaderSize() || data.byteLength > MAX_UPLOAD_BYTES) {
            return null;
        }
        const wait = SyncReplyWait.create(data, this.m_syncWait);
        if (!wait) {
            return null;
        }

        this.m_pendingUpload.push(data.slice());

        this.m_syncWait = wait;
        try {
            while (wait.result === undefined && !this.m_closed) {
                while (wait.result === undefined && !this.m_closed && this.m_inboundQueue.length > 0) {
                    const nextFrame = this.m_inboundQueue.shift()!;
                    if (!wait.accept(nextFrame)) {
                        this.m_inboundHandler?.(nextFrame);
                    }
                }
                if (wait.result !== undefined || this.m_closed) {
                    break;
                }

                if (!this.pollOnce()) {
                    break;
                }
            }
        } finally {
            this.m_syncWait = wait.parent;
            if (this.m_syncWait === null && !this.m_closed) {
                this.finishPolling();
            }
        }

        return wait.result ?? null;
    }

    /** 中间批次只确认接收，最后一批或空请求才等待下行帧。 */
    private pollOnce(): boolean {
        do {
            const body = takeUploadBatch(this.m_pendingUpload);
            const more = this.m_pendingUpload.length > 0;
            if (!this.postSyncBatch(body, more ? "more" : "poll")) {
                /** 单批也可能携带宿主正在等待的反调回复。断开当前连接解除等待，避免重发。 */
                this.m_closeChannel();
                return false;
            }
        } while (this.m_pendingUpload.length > 0);
        return true;
    }

    /** 只解除宿主的轮询等待。已排队的回复随 Reset 返回，尚未完成的请求继续通过 WebSocket 收包。 */
    private finishPolling(): void {
        if (this.m_needsReset) {
            this.m_needsReset = false;
            if (!this.postSyncBatch(null, "reset")) {
                // 无法确认下行通道时由断连流程结束异步等待，避免重放已经执行的业务请求。
                this.m_closeChannel();
                return;
            }
        }
        this.flushLeftoverOutbound();
        this.scheduleTrailingInboundDrain();
    }

    /** 发送一批上行帧或轮询控制请求，收到的下行帧先入共享队列，再由等待循环消费。 */
    private postSyncBatch(body: Uint8Array | null, mode: "poll" | "more" | "reset"): boolean {
        try {
            const xhr = new XMLHttpRequest();
            xhr.open("POST", mode === "more" ? this.m_wheelUrl + "?more=1" : this.m_wheelUrl, false);
            xhr.overrideMimeType(BINARY_TEXT_MIME);
            xhr.setRequestHeader("Content-Type", "application/octet-stream");
            xhr.setRequestHeader("X-RapidLink-Client-Id", this.m_clientIdHeader);
            if (mode === "reset") {
                xhr.setRequestHeader("X-RapidLink-Wheel-Reset", "1");
            }
            xhr.send(body);
            if (xhr.status !== 200 && xhr.status !== 204) {
                return false;
            }
            const text = xhr.responseText;
            // 空响应表示长轮询续期或重置时没有积压消息。
            return text.length === 0 || splitEnvelopeBatch(decodeBinaryText(text), this.m_inboundQueue);
        } catch {
            return false;
        }
    }

    /** 离开轮询后，将仍未随 HTTP 发出的帧按原顺序交回 WebSocket。 */
    private flushLeftoverOutbound(): void {
        if (this.m_pendingUpload.length === 0) {
            return;
        }
        const pending = this.m_pendingUpload.splice(0, this.m_pendingUpload.length);
        for (const frame of pending) {
            try {
                this.m_fallbackSend(frame);
            } catch {
                // 忽略底层 WebSocket 已关闭异常
            }
        }
    }

    /** 最外层同步调用返回后再派发尾随帧。若中途再次同步等待，剩余帧由新等待层处理。 */
    private scheduleTrailingInboundDrain(): void {
        if (this.m_inboundQueue.length === 0 || this.m_drainScheduled) {
            return;
        }
        this.m_drainScheduled = true;
        queueMicrotask(() => {
            this.m_drainScheduled = false;
            while (!this.m_closed && this.m_syncWait === null && this.m_inboundQueue.length > 0) {
                const frame = this.m_inboundQueue.shift()!;
                this.m_inboundHandler?.(frame);
            }
        });
    }
}
