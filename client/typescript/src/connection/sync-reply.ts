import { decodeEnvelope, EnvelopeCtrl, EnvelopeType, envelopePayloadType } from "@rapidlink/envelope";

/** 当前连接的同步等待。每次重入保留父层，实际返回顺序仍由调用栈决定。 */
export class SyncReplyWait {
    /** undefined 继续等待，null 已取消，其他值为收到的回复。 */
    result: Uint8Array | null | undefined;

    private constructor(
        private readonly version: number,
        private readonly id: number,
        private readonly seq: number,
        readonly parent: SyncReplyWait | null,
    ) {}

    /** 仅对协议有效且要求回执的帧建立同步等待。 */
    static create(frame: Uint8Array, parent: SyncReplyWait | null): SyncReplyWait | null {
        const request = decodeEnvelope(frame);
        if (!request || !(request.ctrl & EnvelopeCtrl.ExpectReply)) {
            return null;
        }
        return new SyncReplyWait(request.version, request.id, request.seq, parent);
    }

    /** 本地发出取消后宿主可能不会再发任何帧。普通外发回复不能完成自己的等待。 */
    onSend(frame: Uint8Array): void {
        if (envelopePayloadType(frame) === EnvelopeType.Cancel) {
            this.accept(frame);
        }
    }

    /** 回复和指定序号的取消只匹配一层，整任务取消要遍历所有同 ID 的等待。 */
    accept(frame: Uint8Array): boolean {
        const type = envelopePayloadType(frame);
        if (type !== EnvelopeType.Response && type !== EnvelopeType.Cancel) {
            return false;
        }
        const message = decodeEnvelope(frame);
        if (!message || message.version !== this.version) {
            return false;
        }
        const { id, seq } = message;
        const cancelAll = type === EnvelopeType.Cancel && seq === 0;
        for (let wait: SyncReplyWait | null = this; wait; wait = wait.parent) {
            if (wait.result !== undefined || wait.id !== id || (!cancelAll && wait.seq !== seq)) {
                continue;
            }
            wait.result = type === EnvelopeType.Cancel ? null : frame;
            if (!cancelAll) {
                return true;
            }
        }
        // 整流取消还须派发给任务层，清理同一 ID 的异步等待。
        return false;
    }
}
