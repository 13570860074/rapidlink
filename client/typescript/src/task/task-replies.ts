import { EnvelopeCtrl, type IEnvelope } from "@rapidlink/envelope";
import { NodeKeepAlive } from "@/utils/node-keep-alive";

export type ReplyCallback = (reply: Required<IEnvelope> | null) => void;
export type InboundReply = Pick<Required<IEnvelope>, "id" | "seq" | "flag">;

type Key = number | string;
export interface AsyncWait {
    id: number;
    callback?: ReplyCallback;
    queued: boolean;
}

function keyOf(id: number, seq: number): Key {
    return seq === 0 ? id : `${id}:${seq}`;
}

/** 一个连接的回复状态。同步等待仅占用键，实际的阻塞和唤醒由传输层负责。 */
export class TaskReplies {
    private readonly m_async = new Map<Key, AsyncWait>();
    private readonly m_keepAlive = new NodeKeepAlive();
    /** 常用的无序号同步调用直接占用一个数值槽，嵌套或带序号才建表。 */
    private m_syncId = 0;
    private m_sync?: Map<Key, number>;
    private m_inbound?: Map<Key, InboundReply>;

    constructor(readonly version: number, readonly syncFlag = false) {}

    /** 普通同步入口和直接写包头的快速入口共用。 */
    get syncCtrl(): number {
        return this.syncFlag ? EnvelopeCtrl.ExpectReply | EnvelopeCtrl.Sync : EnvelopeCtrl.ExpectReply;
    }

    private inFlight(key: Key): boolean {
        return this.m_syncId === key || this.m_async.has(key) || this.m_sync?.has(key) === true;
    }

    acquireSync(id: number, seq = 0): boolean {
        const key = keyOf(id, seq);
        if (this.inFlight(key)) {
            return false;
        }
        if (seq === 0 && this.m_syncId === 0) {
            this.m_syncId = id;
        } else {
            (this.m_sync ??= new Map()).set(key, id);
        }
        return true;
    }

    releaseSync(id: number, seq = 0): void {
        if (seq === 0 && this.m_syncId === id) {
            this.m_syncId = 0;
            return;
        }
        this.m_sync?.delete(keyOf(id, seq));
        if (this.m_sync?.size === 0) {
            this.m_sync = undefined;
        }
    }

    /** 没有独立 callback 的 ExpectReply 也要占用键，回复交给 onReply。 */
    addAsync(id: number, seq: number, callback?: ReplyCallback, queued = false): AsyncWait | null {
        const key = keyOf(id, seq);
        if (this.inFlight(key)) {
            return null;
        }
        const wait = { id, callback, queued };
        this.m_async.set(key, wait);
        this.m_keepAlive.set(true);
        return wait;
    }

    /** 排队期间占用键；取消后重新使用同一键时，旧发送项不再有效。 */
    pending(id: number, seq: number): AsyncWait | undefined {
        return this.m_async.get(keyOf(id, seq));
    }

    /** 发送失败时仅撤销本次登记，避免误删重入后复用同一键的新请求。 */
    takeAsync(id: number, seq: number, expected?: AsyncWait): AsyncWait | undefined {
        const key = keyOf(id, seq);
        const wait = this.m_async.get(key);
        if (!wait || (expected && wait !== expected)) {
            return undefined;
        }
        this.m_async.delete(key);
        this.m_keepAlive.set(this.m_async.size > 0);
        return wait;
    }

    /** 先摘除全部匹配项，再由调用方通知业务层。seq 为零时取消同一 ID 下的整条流。 */
    cancel(id: number, seq: number): { matched: boolean; callbacks: ReplyCallback[] } {
        const callbacks: ReplyCallback[] = [];
        if (seq !== 0) {
            const wait = this.takeAsync(id, seq);
            if (wait?.callback) {
                callbacks.push(wait.callback);
            }
            return { matched: !!wait, callbacks };
        }
        let matched = this.m_syncId === id;
        for (const [key, wait] of this.m_async) {
            if (wait.id === id) {
                matched = true;
                this.m_async.delete(key);
                if (wait.callback) {
                    callbacks.push(wait.callback);
                }
            }
        }
        this.m_keepAlive.set(this.m_async.size > 0);
        // 同步键在退出对应调用栈时释放。整流取消会由传输层继续转发给任务层。
        if (!matched && this.m_sync) {
            for (const taskId of this.m_sync.values()) {
                if (taskId === id) {
                    matched = true;
                    break;
                }
            }
        }
        return { matched, callbacks };
    }

    /** 只保留回执标识，同一键取消并复用后旧回调无法再自动回复。 */
    beginInbound({ id, seq, flag }: InboundReply): InboundReply | null {
        const key = keyOf(id, seq);
        if (this.m_inbound?.has(key)) {
            return null;
        }
        const reply = { id, seq, flag };
        (this.m_inbound ??= new Map()).set(key, reply);
        return reply;
    }

    owns(reply: InboundReply): boolean {
        return this.m_inbound?.get(keyOf(reply.id, reply.seq)) === reply;
    }

    takeInbound(id: number, seq: number): boolean {
        return this.m_inbound?.delete(keyOf(id, seq)) ?? false;
    }

    cancelInbound(id: number, seq: number): void {
        if (seq !== 0) {
            this.takeInbound(id, seq);
        } else if (this.m_inbound) {
            for (const [key, reply] of this.m_inbound) {
                if (reply.id === id) {
                    this.m_inbound.delete(key);
                }
            }
        }
    }

    close(): ReplyCallback[] {
        const callbacks: ReplyCallback[] = [];
        for (const wait of this.m_async.values()) {
            if (wait.callback) {
                callbacks.push(wait.callback);
            }
        }
        this.m_async.clear();
        this.m_keepAlive.set(false);
        this.m_syncId = 0;
        this.m_sync = undefined;
        this.m_inbound = undefined;
        return callbacks;
    }
}
