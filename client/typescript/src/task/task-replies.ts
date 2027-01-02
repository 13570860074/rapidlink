import type { RuntimeAsyncCallback } from "@/types/message";
import { EnvelopeCtrl, type IWireEnvelope } from "@rapidlink/envelope";
import { NodeKeepAlive } from "@/utils/node-keep-alive";
import type { AdapterBinding } from "@/runtime-adapter";

/** 单次回复回调。未能交付回复时传入 null，连接由登记等待的调用方确定。 */
export type ReplyCallback = RuntimeAsyncCallback;
/** 异步回复仅需入站帧的匹配字段和调用链，避免长期持有完整业务载荷。 */
export type InboundReply = Pick<Required<IWireEnvelope>, "id" | "seq" | "flag" | "causalityId">;

/** 普通任务使用数值键。流或事件使用带序号的组合键，避免并发帧相互覆盖。 */
type Key = number | string;
/** 出站异步等待项。除匹配键外，还用其对象身份区分同一键的多次登记。 */
export interface AsyncWait {
    id: number;
    /** 未设置专属回调时，匹配到的回复由全局 onReply 接收。 */
    callback?: ReplyCallback;
    /** 已保留匹配键，但还没有交给通道发送。 */
    queued: boolean;
}

/** seq 为 0 的常用请求直接以 ID 查表，避免每次调用都拼接字符串。 */
function keyOf(id: number, seq: number): Key {
    return seq === 0 ? id : `${id}:${seq}`;
}

/** 一个连接的回复状态。同步等待仅占用键，实际的阻塞和唤醒由传输层负责。 */
export class TaskReplies {
    /** 本连接已登记的异步等待，包含尚未发出的延期请求。 */
    private readonly m_async = new Map<Key, AsyncWait>();
    /** 存在等待中的异步请求时保持 Node 事件循环运行。 */
    private readonly m_keepAlive = new NodeKeepAlive();
    /** 常用的无序号同步调用直接占用一个数值槽，嵌套或带序号才建表。 */
    private m_syncId = 0;
    /** 嵌套等待或带序号的等待按键登记，值保留原 ID，便于识别整流取消。 */
    private m_sync?: Map<Key, number>;
    /** 入站待回复表与出站等待表分开维护，允许双方在同一连接上相互调用。 */
    private m_inbound?: Map<Key, InboundReply>;

    /** 监听器随原连接保存，延期通知不通过可能被复用的 clientId 重新查找适配器。 */
    constructor(readonly version: number, readonly syncFlag = false, readonly binding?: AdapterBinding) {}

    /** 普通同步入口和直接写包头的快速入口共用。 */
    get syncCtrl(): number {
        return this.syncFlag ? EnvelopeCtrl.ExpectReply | EnvelopeCtrl.Sync : EnvelopeCtrl.ExpectReply;
    }

    /** 同步和异步等待共用匹配键，同一回复只能交给一个调用者。 */
    private inFlight(key: Key): boolean {
        return this.m_syncId === key || this.m_async.has(key) || this.m_sync?.has(key) === true;
    }

    /** 进入阻塞等待前占用匹配键，冲突时返回 false，调用方不再发送。 */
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

    /** 热路径无序号同步等待独占单槽（跳过 keyOf 与 Map 检查） */
    acquireSyncFast(id: number): boolean {
        if (this.m_syncId === 0 && this.m_async.size === 0 && this.m_sync === undefined) {
            this.m_syncId = id;
            return true;
        }
        return this.acquireSync(id, 0);
    }

    /** 在同步调用的 finally 中释放匹配键，包括失败和取消路径。 */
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

    releaseSyncFast(id: number): void {
        if (this.m_syncId === id) {
            this.m_syncId = 0;
            return;
        }
        this.releaseSync(id, 0);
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
    beginInbound({ id, seq, flag, causalityId }: InboundReply): InboundReply | null {
        const key = keyOf(id, seq);
        if (this.m_inbound?.has(key)) {
            return null;
        }
        const reply = { id, seq, flag, causalityId };
        (this.m_inbound ??= new Map()).set(key, reply);
        return reply;
    }

    /** 取回入站时保存的调用链。undefined 表示没有回复资格，0n 表示原帧没有携带非零调用链标识。 */
    inboundCausalityId(id: number, seq: number): bigint | undefined {
        return this.m_inbound?.get(keyOf(id, seq))?.causalityId;
    }

    /** 检查是否仍是最初登记的那次调用，防止迟到的异常替已复用该键的新请求回错。 */
    owns(reply: InboundReply): boolean {
        return this.m_inbound?.get(keyOf(reply.id, reply.seq)) === reply;
    }

    /** 发送回复前消费一次回复资格。重复回复或取消之后回复返回 false。 */
    takeInbound(id: number, seq: number): boolean {
        return this.m_inbound?.delete(keyOf(id, seq)) ?? false;
    }

    /** 取消时让未完成的业务处理器失去回复资格。序号为 0 时覆盖该 ID 的所有帧。 */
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

    /** 清空连接状态并归还待通知的回调，交由任务管理器按断连顺序派发。 */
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
