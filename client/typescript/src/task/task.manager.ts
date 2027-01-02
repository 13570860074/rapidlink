import type { AdapterBinding, RuntimeAdapter } from "@/runtime-adapter";
import { MAX_WIRE_FRAME_BYTES } from "@/wire-limits";
import { TaskReplies, type AsyncWait, type InboundReply, type ReplyCallback } from "./task-replies";
import { Manager } from "../application/manager";
import { EngineEvent, invokeListener } from "@/utils/event";
import {
    EnvelopeCtrl,
    EnvelopeType,
    decodeEnvelope,
    encodeEnvelope,
    envelopeHeaderSize,
    envelopePayloadVersion,
    envelopePayloadCtrl,
    envelopePayloadSeq,
    envelopeProtoVersion,
    readEnvelopePayload,
    writeEnvelopeHeader,
} from "@rapidlink/envelope";
import { dispatchSubscription } from "./event-subscriptions";
import { businessEnvelope, canWaitForReply } from "./task-messages";
import type { IRuntimeEnvelope, IRuntimeSendOptions, IRuntimeWaitOptions, RuntimeAsyncCallback } from "@/types/message";
import type { IWireEnvelope } from "@rapidlink/envelope";
import { EEventState } from "@/event/event.manager";

/** 任务管理器内部派发事件类型 */
export enum ETaskEventType {
    kOpen,
    kClose,
    kTask,
    kStream,
    kEvent,
    kCancel,
    kReply,
    kAdapterOpen,
    kAdapterClose,
}

/** 同一 JS 线程中的所有 Runtime 共用阻塞深度，Worker 各自独立。 */
const syncStateKey = Symbol.for("rapidlink.client.syncState");
/** 同线程可以有多个 RuntimeClient。同步回调跨连接时，等待栈和当前处理的调用链仍由这个线程共享。 */
interface SyncState {
    /** 尚未返回的同步调用层数，包括直接写入缓冲区的快速调用。 */
    depth: number;
    /** 当前正在执行的入站处理器和完成回调层数，非零时推迟新的异步工作。 */
    dispatchDepth: number;
    /** 栈顶正在等待的调用链。只有同链同步反调可以进入等待中的业务代码。 */
    waiting: bigint;
    /** 当前入站处理器可传给直接同步子调用的标识。处理器返回后恢复，await 续体不会继承。 */
    dispatch: bigint;
    /** 本线程最近分配的独立调用链标识，与每个连接的任务 ID 分开计数。 */
    lastId: bigint;
    /** 32 位高低字表示，保持纯数据属性隐藏类以防 V8 字典退化。 */
    lastLo: number;
    lastHi: number;
    waitingLo: number;
    waitingHi: number;
    waitingDirty: boolean;
}

/** 随机选择计数起点，降低不同线程或进程独立发起调用时发生重号的概率。 */
function initialCausalityWords(): [number, number] {
    const words = new Uint32Array(2);
    if (globalThis.crypto?.getRandomValues) {
        globalThis.crypto.getRandomValues(words);
    } else {
        // 部分 JS 宿主没有 Web Crypto。标识只用于调度。
        words[0] = Math.random() * 0x100000000;
        words[1] = Math.random() * 0x100000000;
    }
    if (words[0] === 0 && words[1] === 0) {
        words[0] = 1;
    }
    return [words[0] >>> 0, words[1] >>> 0];
}

const scope = globalThis as Record<symbol, SyncState>;
const syncState: SyncState = scope[syncStateKey] ?? (() => {
    const [lo, hi] = initialCausalityWords();
    const state: SyncState = {
        depth: 0,
        dispatchDepth: 0,
        waiting: 0n,
        dispatch: 0n,
        lastId: (BigInt(hi) << 32n) | BigInt(lo),
        lastLo: lo,
        lastHi: hi,
        waitingLo: 0,
        waitingHi: 0,
        waitingDirty: false,
    };
    scope[syncStateKey] = state;
    return state;
})();

if (syncState.lastLo === undefined) {
    // 兼容同线程内已由旧版副本创建的 syncState 对象，保持纯数据属性，绝不使用 defineProperty getter/setter。
    const initLast = syncState.lastId ?? 1n;
    const initWait = syncState.waiting ?? 0n;
    syncState.lastLo = Number(initLast & 0xffffffffn) >>> 0;
    syncState.lastHi = Number((initLast >> 32n) & 0xffffffffn) >>> 0;
    syncState.waitingLo = Number(initWait & 0xffffffffn) >>> 0;
    syncState.waitingHi = Number((initWait >> 32n) & 0xffffffffn) >>> 0;
    syncState.waitingDirty = false;
}

function currentWaitingCausalityId(): bigint {
    if (syncState.waitingDirty) {
        syncState.waiting = (BigInt(syncState.waitingHi >>> 0) << 32n) | BigInt(syncState.waitingLo >>> 0);
        syncState.waitingDirty = false;
    }
    return syncState.waiting;
}

function nextCausalityWords(): void {
    let lo = (syncState.lastLo + 1) >>> 0;
    let hi = syncState.lastHi;
    if (lo === 0) {
        hi = (hi + 1) >>> 0;
        if (hi === 0) lo = 1;
    }
    syncState.lastLo = lo;
    syncState.lastHi = hi;
}

/** 按无符号 64 位递增，回绕时跳过表示无调用上下文的 0。 */
function nextCausalityId(): bigint {
    nextCausalityWords();
    const id = (BigInt(syncState.lastHi >>> 0) << 32n) | BigInt(syncState.lastLo >>> 0);
    syncState.lastId = id;
    return id;
}

// 等待泵内只有入站业务处理器可以重新建立直接反调上下文。
function enterWait(causalityId: bigint): bigint {
    const parent = currentWaitingCausalityId();
    syncState.waiting = causalityId;
    syncState.waitingLo = Number(causalityId & 0xffffffffn) >>> 0;
    syncState.waitingHi = Number((causalityId >> 32n) & 0xffffffffn) >>> 0;
    syncState.waitingDirty = false;
    syncState.dispatch = 0n;
    syncState.depth++;
    return parent;
}

/** 恢复父层等待标识和调用者的派发上下文，保证连续两次同步子调用可沿用同一链。 */
function leaveWait(parent: bigint, caller: bigint): void {
    syncState.depth--;
    syncState.dispatch = caller;
    syncState.waiting = parent;
    syncState.waitingLo = Number(parent & 0xffffffffn) >>> 0;
    syncState.waitingHi = Number((parent >> 32n) & 0xffffffffn) >>> 0;
    syncState.waitingDirty = false;
}

/** 已登记等待但尚未交给通道的请求。排队期间独占编码后的字节。 */
interface QueuedSend {
    clientId: number;
    replies: TaskReplies;
    wait: AsyncWait;
    type: EnvelopeType;
    seq: number;
    bytes: Uint8Array;
}

/** 延期派发的入站帧。保留原连接的回复表，用于识别断开后被复用的 clientId。 */
interface QueuedInbound {
    clientId: number;
    replies: TaskReplies;
    eventType: ETaskEventType;
    envelope: Required<IWireEnvelope>;
}

/** 已经匹配的完成通知。destroying 为 true 时停止投递业务结果，并以 null 结束专属等待。 */
type Completion = (destroying: boolean) => void;
/** 发送、入站和完成通知共享一条有序队列，避免新请求越过已匹配的回复。 */
type Work = QueuedSend | QueuedInbound | Completion;

/** 脚本端只管理当前连接的收发、回执和回调，跨插件调用顺序由宿主协调。 */
export class TaskManager extends Manager {

    /** 空载荷复用缓冲区，避免无载荷帧重复分配 */
    private static readonly kEmptyPayload: Uint8Array = new Uint8Array(0);
    private static readonly kTextEncoder: TextEncoder = new TextEncoder();
    private static readonly kBusy = TaskManager.kTextEncoder.encode("Busy");
    private static readonly kTextDecoder: TextDecoder = new TextDecoder("utf-8", { fatal: false });

    /** 脚本端任务/流 ID 分配器（奇数步进 1, 3, 5...，上限 2^52-1，与宿主偶数号段及连接层控制 ID 段物理隔离） */
    private static readonly kMaxBusinessTaskId: number = 0x000fffffffffffff;
    /** 与 common/sync-limits.h 一致，覆盖 Native、HTTP Wheel 和 WASM 同步入口。 */
    private static readonly kMaxSyncDepth: number = 64;
    private m_taskId: number = 1;

    /** 每个连接的等待表独立，同一 ID 在不同宿主连接上可以分别匹配。 */
    private readonly m_clients = new Map<number, TaskReplies>();
    private m_cachedClientId = 0;
    private m_cachedReplies?: TaskReplies;
    private readonly m_event = new EngineEvent();
    /** Set 按插入顺序遍历，支持取消和同流同步调用提前取走指定项。 */
    private readonly m_work = new Set<Work>();
    /** 当前排队的唤醒函数，同时用于识别销毁前留下的旧回调。 */
    private m_scheduled?: () => void;

    private repliesOf(clientId: number): TaskReplies | undefined {
        if (clientId !== 0 && clientId === this.m_cachedClientId) {
            return this.m_cachedReplies;
        }
        const replies = this.m_clients.get(clientId);
        if (replies) {
            this.m_cachedClientId = clientId;
            this.m_cachedReplies = replies;
        }
        return replies;
    }

    /** 同步栈、用户回调及已排队的前序工作都会影响当前异步请求的发送时机。 */
    private shouldDefer(): boolean {
        return syncState.depth > 0 || syncState.dispatchDepth > 0 || this.m_work.size > 0;
    }

    /** 等当前 JS 调用栈退出，不能在 sendSync 的 finally 中插入用户代码。 */
    private enqueue(work: Work): void {
        this.m_work.add(work);
        this.scheduleDrain();
    }

    /** 同一时刻只安排一次排空。若微任务在重入期间执行，改用定时器等外层调用退出。 */
    private scheduleDrain(): void {
        if (this.m_scheduled || !this.m_work.size) return;
        const run = () => {
            // 销毁前投递的微任务或定时器不能处理重新初始化后的队列。
            if (this.m_scheduled !== run) return;
            if (syncState.depth || syncState.dispatchDepth) {
                setTimeout(run, 0);
                return;
            }
            this.m_scheduled = undefined;
            this.drain();
        };
        this.m_scheduled = run;
        queueMicrotask(run);
    }

    /** 每轮只消费进入时已有的工作，即使用户回调抛错也会重新安排剩余项。 */
    private drain(): void {
        // 按快照处理，新产生的工作留到下一轮。同步流帧可能已提前取走前序帧。
        try {
            for (const work of Array.from(this.m_work)) {
                if (!this.m_work.delete(work)) continue;
                if (typeof work === "function") this.dispatchCompletion(work, false);
                else if ("envelope" in work) this.dispatchQueuedInbound(work);
                else this.sendQueued(work);
            }
        } finally {
            this.scheduleDrain();
        }
    }

    /** 完成回调内的新异步请求应排在当前派发之后，异常退出时也要恢复深度。 */
    private dispatchCompletion(fn: Completion, destroying: boolean): void {
        syncState.dispatchDepth++;
        try {
            fn(destroying);
        } finally {
            syncState.dispatchDepth--;
        }
    }

    /** 回复可以立即匹配，但向业务层交付结果必须遵循当前调用栈的派发顺序。 */
    private complete(fn: Completion): void {
        if (this.shouldDefer()) this.enqueue(fn);
        else this.dispatchCompletion(fn, false);
    }

    /** 发送前校验连接和等待项的对象身份。任务在排队期间可能已被取消，ID 也可能已复用。 */
    private sendQueued({ clientId, replies, wait, seq, bytes }: QueuedSend): void {
        if (this.m_clients.get(clientId) !== replies || replies.pending(wait.id, seq) !== wait) return;
        wait.queued = false;
        const sent = this.m_application.connectManager().sendMsg(clientId, bytes);
        if (!sent && replies.takeAsync(wait.id, seq, wait)) {
            if (wait.callback) this.notifyCancelled([wait.callback]);
            else this.complete(destroying => {
                if (destroying) return;
                this.emitMessage(replies, ETaskEventType.kCancel, clientId, {
                    type: EnvelopeType.Cancel, ctrl: 0, id: wait.id, seq,
                    flag: 0, payload: TaskManager.kEmptyPayload,
                });
            });
        }
    }

    /** 同一条流或订阅的后续单向帧、同步帧不能越过尚未发送的前序帧。 */
    private sendPrecedingFrames(clientId: number, type: EnvelopeType, id: number): void {
        if (!this.m_work.size || (type !== EnvelopeType.Stream && type !== EnvelopeType.Event)) return;
        for (const work of Array.from(this.m_work)) {
            if (typeof work !== "function" && "wait" in work && work.clientId === clientId &&
                work.type === type && work.wait.id === id && this.m_work.delete(work)) {
                this.sendQueued(work);
            }
        }
    }

    // 预注册的数组地址在整个连接期间保持不变，超过容量的帧走独立缓冲区。
    private static readonly kSyncReplyBytes = 64 * 1024;
    private readonly m_sendBuffer = new Uint8Array(4096);
    private readonly m_sendWords = new Uint32Array(this.m_sendBuffer.buffer, 0, 4);
    private readonly m_syncReplyBuffer = new Uint8Array(TaskManager.kSyncReplyBytes);
    private readonly m_syncReplyArrayBuffer = this.m_syncReplyBuffer.buffer;
    /** 外层同步调用借用共享缓冲区期间，嵌套调用必须使用独立存储。 */
    private m_syncInUse: boolean = false;
    /** 原生层为当前实例登记的缓冲槽，0 表示尚未登记。 */
    private m_syncSlotId: number = 0;
    /** 小载荷 4 参数极速同步直调函数缓存（仅用于已登记的原生连接） */
    private m_fastInlineClientId = 0;
    private m_fastInlineFn?: (clientId: number, slotId: number, flag: number, payloadLen: number) => number;

    /** 停止收发，结算等待中的回调，再移除业务监听器。旧队列不能跨越下一次初始化。 */
    destroy(): void {
        // 预注册缓冲区由持有原生绑定的连接服务统一注销。
        this.m_syncSlotId = 0;
        this.m_cachedClientId = 0;
        this.m_cachedReplies = undefined;
        this.m_fastInlineClientId = 0;
        this.m_fastInlineFn = undefined;
        for (const clientId of this.m_clients.keys()) {
            this.closeClient(clientId);
        }
        // 已匹配的回复已经离开等待表。保留结算和关闭通知，丢弃尚未派发的业务帧。
        this.m_scheduled = undefined;
        const pending = Array.from(this.m_work);
        this.m_work.clear();
        for (const work of pending) {
            if (typeof work === "function") this.dispatchCompletion(work, true);
        }
        this.m_event.removeAllListeners();
    }

    /** 先撤销连接，再按顺序交付已经匹配的结果、失败通知和关闭事件。未公开的连接不触发 onClose。 */
    private closeClient(clientId: number, exposed = false): void {
        if (clientId === this.m_cachedClientId) {
            this.m_cachedClientId = 0;
            this.m_cachedReplies = undefined;
        }
        if (clientId === this.m_fastInlineClientId) {
            this.m_fastInlineClientId = 0;
            this.m_fastInlineFn = undefined;
        }
        const replies = this.m_clients.get(clientId);
        if (!replies) return;
        this.m_clients.delete(clientId);
        const binding = replies.binding;
        binding?.detach();
        // 只撤销这条连接的收发帧。已匹配的完成通知保留在原位。
        for (const work of this.m_work) {
            if (typeof work !== "function" && work.replies === replies) this.m_work.delete(work);
        }
        const defer = this.shouldDefer();
        // 在执行任何用户代码前排好整个关闭序列，允许失败回调中再次关闭或销毁。
        for (const callback of replies.close()) {
            this.m_work.add(() => invokeListener(callback, [null]));
        }
        if (exposed) this.m_work.add(() => {
            if (binding) {
                binding.events.emit(ETaskEventType.kClose);
                binding.events.removeAllListeners();
                this.m_event.emit(ETaskEventType.kAdapterClose, binding.adapter);
            }
            this.m_event.emit(ETaskEventType.kClose, clientId);
        });
        if (defer) this.scheduleDrain();
        else this.drain();
    }

    /** 先准备收发状态，允许 onBeforeExpose 发起初始化请求。 */
    prepareClient(clientId: number, envelopeVersion?: number, syncFlag = false, binding?: AdapterBinding): void {
        if (clientId === this.m_cachedClientId) {
            this.m_cachedClientId = 0;
            this.m_cachedReplies = undefined;
        }
        if (clientId === this.m_fastInlineClientId) {
            this.m_fastInlineClientId = 0;
            this.m_fastInlineFn = undefined;
        }
        this.m_clients.set(clientId, new TaskReplies(envelopeVersion ?? envelopeProtoVersion(), syncFlag, binding));
    }

    /** 注册底层连接桥接事件（连接打开、断开、收到二进制帧） */
    async init(): Promise<void> {
        const eventManager = this.m_application.eventManager();

        eventManager.on(EEventState.kScriptHostBridge_Open, (clientId: number) => {
            const replies = this.m_clients.get(clientId);
            const binding = replies?.binding;
            if (binding) {
                this.m_event.emit(ETaskEventType.kAdapterOpen, binding.adapter);
                if (this.m_clients.get(clientId) !== replies) return;
                binding.events.emit(ETaskEventType.kOpen);
            }
            if (this.m_clients.get(clientId) === replies) this.m_event.emit(ETaskEventType.kOpen, clientId);
        });

        eventManager.on(EEventState.kScriptHostBridge_Close, (clientId: number, exposed = true) => {
            this.closeClient(clientId, exposed);
        });

        // 收到二进制帧：解码信封并按消息类型互斥派发（与 rapidlink::FTaskManager::implement 镜像）
        eventManager.on(EEventState.kScriptHostBridge_RecvMsg, (clientId: number, data: Uint8Array) => {
            const replies = this.m_clients.get(clientId);
            if (!replies || data === null) {
                return;
            }
            const envelope = decodeEnvelope(data);
            if (envelope === null || envelope.version !== replies.version) {
                return;
            }

            const seq = envelope.seq;
            switch (envelope.type) {
                case EnvelopeType.Request:
                    this.routeInbound(ETaskEventType.kTask, clientId, replies, envelope);
                    break;
                case EnvelopeType.Response: {
                    // 优先消费匹配的等待回调，未命中则作为兜底回复派发
                    // 尚未真正发出的请求不可能已有回复，不能让迟到帧取走它的等待项。
                    if (replies.pending(envelope.id, seq)?.queued) break;
                    const waiting = replies.takeAsync(envelope.id, seq);
                    // decodeEnvelope 的 payload 可能借用通道缓冲区。
                    const reply = businessEnvelope(envelope);
                    if (this.shouldDefer()) reply.payload = new Uint8Array(envelope.payload);
                    this.complete(destroying => {
                        if (waiting?.callback) {
                            invokeListener(waiting.callback, [destroying ? null : reply]);
                            return;
                        }
                        if (destroying) return;
                        // 正常关闭仍交付已匹配的 ExpectReply，不向复用同一 ID 的新连接投递。
                        const current = this.m_clients.get(clientId);
                        if (current === replies || (!current && waiting)) {
                            this.emitMessage(replies, ETaskEventType.kReply, clientId, reply);
                        }
                    });
                    break;
                }
                case EnvelopeType.Stream:
                    this.routeInbound(ETaskEventType.kStream, clientId, replies, envelope);
                    break;
                case EnvelopeType.Event:
                    this.routeInbound(ETaskEventType.kEvent, clientId, replies, envelope);
                    break;
                case EnvelopeType.Cancel: {
                    this.discardInbound(replies, envelope.id, seq);
                    const { matched, callbacks } = replies.cancel(envelope.id, seq);
                    this.notifyCancelled(callbacks);
                    if (!matched) {
                        this.emitMessage(replies, ETaskEventType.kCancel, clientId, businessEnvelope(envelope));
                    }
                    break;
                }
            }
        });
    }

    /** 客户端只分配业务区间内的奇数 ID，宿主主动发起的调用使用偶数。 */
    private static isValidBusinessOddId(id: number): boolean {
        return Number.isSafeInteger(id) && id >= 1 && id <= TaskManager.kMaxBusinessTaskId && id % 2 === 1;
    }

    /** 接受手动指定的 ID 或序号后前移分配器，避免下一次自动分配立即重号。 */
    private advanceTaskIdPast(usedId: number): void {
        if (usedId >= this.m_taskId) {
            const next = usedId + 2;
            this.m_taskId = next <= TaskManager.kMaxBusinessTaskId ? next : 1;
        }
    }

    /** 分配下一个奇数任务/流 ID（溢出业务号段上限后回绕至 1） */
    nextId(): number {
        const id = this.m_taskId;
        const next = id + 2;
        this.m_taskId = next <= TaskManager.kMaxBusinessTaskId ? next : 1;
        return id;
    }

    /* ============================== 协议发送三原语（对齐 runtime） ============================== */

    /** 发送一帧信封（传入 callback 时注册单次回复回调并自动补齐 ExpectReply）；成功返回使用的 id，失败返回 0 */
    send<T extends IRuntimeSendOptions>(
        clientId: number, envelope: T, callback?: T extends IRuntimeWaitOptions ? ReplyCallback : never,
    ): number {
        const replies = this.m_clients.get(clientId);
        if (!replies) {
            return 0;
        }
        const type = envelope.type;
        const expectReply = callback !== undefined || ((envelope.ctrl ?? 0) & EnvelopeCtrl.ExpectReply) !== 0;
        if (expectReply && !canWaitForReply(envelope)) return 0;
        const queued = expectReply && this.shouldDefer();
        // 回复可能在异步续体里发出，必须从原请求取回 CID。
        const causalityId = type === EnvelopeType.Response
            ? replies.inboundCausalityId(envelope.id, envelope.seq ?? 0)
            : type === EnvelopeType.Cancel ? 0n : nextCausalityId();
        if (causalityId === undefined) return 0;
        const encoded = this.encode(replies.version, envelope, expectReply ? EnvelopeCtrl.ExpectReply : EnvelopeCtrl.None, causalityId, queued);
        if (!encoded) {
            return 0;
        }
        const { id, seq, bytes } = encoded;
        const connect = this.m_application.connectManager();
        if (type === EnvelopeType.Cancel) {
            this.discardInbound(replies, id, seq);
            // 发送后再回调，防止重入覆盖发送缓冲区。
            const sent = connect.sendMsg(clientId, bytes);
            this.notifyCancelled(replies.cancel(id, seq).callbacks);
            return sent ? id : 0;
        }
        if (type === EnvelopeType.Response && !replies.takeInbound(id, seq)) {
            return 0;
        }
        if (!expectReply) {
            this.sendPrecedingFrames(clientId, type, id);
            return connect.sendMsg(clientId, bytes) ? id : 0;
        }

        const wait = replies.addAsync(id, seq, callback, queued);
        if (!wait) {
            return 0;
        }
        if (wait.queued) {
            this.enqueue({ clientId, replies, wait, type, seq, bytes });
            return id;
        }
        if (!connect.sendMsg(clientId, bytes)) {
            replies.takeAsync(id, seq, wait);
            return 0;
        }
        return id;
    }

    /** JS 反调中传入的 RESPONSE 必须能单向回包，否则对端可能一直阻塞。取消只能显式发起。 */
    private forwardResponse(clientId: number, message: IRuntimeSendOptions): null {
        if (message.type === EnvelopeType.Response) {
            this.send(clientId, message);
        }
        return null;
    }

    /** 异步发送一帧信封并 Promise 等待匹配 RESPONSE；发送失败、取消或断连时返回 null */
    sendAsync(clientId: number, envelope: IRuntimeWaitOptions, onTaskId?: (id: number) => void): Promise<IRuntimeEnvelope | null> {
        if (!canWaitForReply(envelope)) {
            return Promise.resolve(this.forwardResponse(clientId, envelope));
        }
        return new Promise((resolve) => {
            const id = this.send(clientId, envelope, resolve);
            if (id === 0) {
                resolve(null);
            } else {
                onTaskId?.(id);
            }
        });
    }

    /** 当前是否处于同步阻塞请求等待栈中（重入事件回调内不可挂起微任务） */
    isWaitingSync(): boolean {
        return syncState.depth > 0;
    }

    /** 同步阻塞发送请求、流或事件，并等待匹配的 RESPONSE。 */
    sendSync(clientId: number, envelope: IRuntimeWaitOptions): IRuntimeEnvelope | null {
        if (!canWaitForReply(envelope)) {
            return this.forwardResponse(clientId, envelope);
        }
        const replies = this.m_clients.get(clientId);
        if (!replies || syncState.depth >= TaskManager.kMaxSyncDepth) {
            return null;
        }
        const causalityId = syncState.dispatch || nextCausalityId();
        const encoded = this.encode(replies.version, envelope, replies.syncCtrl, causalityId);
        if (!encoded || !replies.acquireSync(encoded.id, encoded.seq)) {
            return null;
        }
        const caller = syncState.dispatch;
        const parent = enterWait(causalityId);
        try {
            this.sendPrecedingFrames(clientId, envelope.type, encoded.id);
            const replyBytes = this.m_application.connectManager().sendSync(clientId, encoded.bytes);
            const reply = replyBytes !== null ? decodeEnvelope(replyBytes) : null;
            return reply?.version === replies.version && reply.type === EnvelopeType.Response && reply.id === encoded.id && reply.seq === encoded.seq
                ? businessEnvelope(reply) : null;
        } finally {
            leaveWait(parent, caller);
            replies.releaseSync(encoded.id, encoded.seq);
        }
    }

    /**
     * 直接返回回复载荷的借用视图，省去业务消息对象和载荷副本。
     * 下一次同线程同步调用可能覆盖此视图，跨调用保留时需要先复制。
     */
    sendRequestSync(clientId: number, flag: number, payload: Uint8Array): Uint8Array | null {
        if (!this.m_syncInUse && payload?.constructor === Uint8Array && payload.byteLength <= 4080) {
            const replies = clientId === this.m_cachedClientId ? this.m_cachedReplies : this.repliesOf(clientId);
            if (replies !== undefined && replies.version === 1 && syncState.depth < TaskManager.kMaxSyncDepth) {
                const connectManager = this.m_application.connectManager();
                let fn = clientId === this.m_fastInlineClientId ? this.m_fastInlineFn : undefined;
                if (fn === undefined) {
                    fn = connectManager.getInlineSyncFastFn(clientId);
                    if (fn !== undefined) {
                        this.m_fastInlineClientId = clientId;
                        this.m_fastInlineFn = fn;
                    }
                }
                if (fn !== undefined) {
                    if (this.m_syncSlotId === 0) {
                        this.m_syncSlotId = connectManager.registerSyncBuffers(this.m_sendBuffer, this.m_syncReplyBuffer);
                    }
                    if (this.m_syncSlotId > 0) {
                        const id = this.nextId();
                        if (!replies.acquireSyncFast(id)) {
                            return null;
                        }
                        const caller = syncState.dispatch;
                        let cLo: number;
                        let cHi: number;
                        if (caller !== 0n) {
                            cLo = Number(caller & 0xffffffffn) >>> 0;
                            cHi = Number((caller >> 32n) & 0xffffffffn) >>> 0;
                        } else {
                            nextCausalityWords();
                            cLo = syncState.lastLo;
                            cHi = syncState.lastHi;
                        }
                        const words = this.m_sendWords;
                        words[0] = id >>> 0;
                        words[1] = id >= 0x100000000 ? (id / 0x100000000) >>> 0 : 0;
                        words[2] = cLo;
                        words[3] = cHi;
                        const payloadLen = payload.byteLength;
                        if (payloadLen > 0) {
                            this.m_sendBuffer.set(payload, 16);
                        }
                        const prevWaitLo = syncState.waitingLo;
                        const prevWaitHi = syncState.waitingHi;
                        const prevWaitDirty = syncState.waitingDirty;
                        syncState.waitingLo = cLo;
                        syncState.waitingHi = cHi;
                        syncState.waitingDirty = true;
                        syncState.dispatch = 0n;
                        syncState.depth++;
                        this.m_syncInUse = true;
                        try {
                            const fastLen = fn(clientId, this.m_syncSlotId, flag >>> 0, payloadLen);
                            if (fastLen < 0) {
                                return null;
                            }
                            const ctrl = this.m_sendBuffer[0] | (this.m_sendBuffer[1] << 8);
                            const where = this.m_sendBuffer[2];
                            const view = where === 1
                                ? new Uint8Array(this.m_syncReplyArrayBuffer, 0, fastLen)
                                : (connectManager.takeSyncOverflow(clientId) ?? TaskManager.kEmptyPayload);
                            if ((ctrl & EnvelopeCtrl.Error) !== 0) {
                                const message = view.byteLength > 0
                                    ? TaskManager.kTextDecoder.decode(view)
                                    : `Remote request failed (flag=${flag})`;
                                throw new Error(message);
                            }
                            return view;
                        } finally {
                            syncState.depth--;
                            syncState.dispatch = caller;
                            syncState.waitingLo = prevWaitLo;
                            syncState.waitingHi = prevWaitHi;
                            syncState.waitingDirty = prevWaitDirty;
                            replies.releaseSyncFast(id);
                            this.m_syncInUse = false;
                        }
                    }
                }
            }
        }
        return this.requestSync(clientId, flag, payload);
    }

    /** null 表示返回独立的业务消息，指定目标视图时尽量复用其内存。 */
    sendTaskSync(clientId: number, flag: number, payload: Uint8Array, destination: Uint8Array | null): IRuntimeEnvelope | null {
        if (!(payload instanceof Uint8Array)) return null;
        return this.requestSync(clientId, flag, payload, destination);
    }

    /**
     * 同步任务共用一次发送和一次等待。内部省略 destination 时只借用载荷，
     * 传 null 时返回独立消息，传入视图时尽量把回复写进该视图。
     */
    private requestSync(clientId: number, flag: number, payload: Uint8Array): Uint8Array | null;
    private requestSync(clientId: number, flag: number, payload: Uint8Array, destination: Uint8Array | null): IRuntimeEnvelope | null;
    private requestSync(clientId: number, flag: number, payload: Uint8Array, destination?: Uint8Array | null): Uint8Array | IRuntimeEnvelope | null {
        const replies = this.repliesOf(clientId);
        if (!replies || syncState.depth >= TaskManager.kMaxSyncDepth) {
            return null;
        }
        const payloadLen = payload?.byteLength;
        if (typeof payloadLen !== "number") {
            return null;
        }
        const version = replies.version;
        const headerSize = version === 1 ? 48 : envelopeHeaderSize(version);
        const totalLen = headerSize + payloadLen;
        if (headerSize === 0 || totalLen > MAX_WIRE_FRAME_BYTES) {
            return null;
        }
        const id = this.nextId();
        if (!replies.acquireSyncFast(id)) {
            return null;
        }

        // 反调可能在外层收包前再次请求。只有最外层可以使用预注册的收发槽。
        const acquiredShared = !this.m_syncInUse;
        const caller = syncState.dispatch;
        let cLo: number;
        let cHi: number;
        if (caller !== 0n) {
            cLo = Number(caller & 0xffffffffn) >>> 0;
            cHi = Number((caller >> 32n) & 0xffffffffn) >>> 0;
        } else {
            nextCausalityWords();
            cLo = syncState.lastLo;
            cHi = syncState.lastHi;
        }
        const prevWaitLo = syncState.waitingLo;
        const prevWaitHi = syncState.waitingHi;
        const prevWaitDirty = syncState.waitingDirty;
        syncState.waitingLo = cLo;
        syncState.waitingHi = cHi;
        syncState.waitingDirty = true;
        syncState.dispatch = 0n;
        syncState.depth++;
        if (acquiredShared) {
            this.m_syncInUse = true;
        }

        try {
            const connectManager = this.m_application.connectManager();
            if (acquiredShared) {
                if (this.m_syncSlotId === 0) {
                    this.m_syncSlotId = connectManager.registerSyncBuffers(this.m_sendBuffer, this.m_syncReplyBuffer);
                }
                if (this.m_syncSlotId > 0) {
                    const fastLen = connectManager.sendRequestSyncFast(
                        clientId, this.m_syncSlotId, id, flag >>> 0, cLo, cHi, payload, destination,
                    );
                    if (fastLen !== undefined) {
                        if (fastLen < 0) {
                            return null;
                        }
                        const ctrl = this.m_sendBuffer[0] | (this.m_sendBuffer[1] << 8);
                        const where = this.m_sendBuffer[2];
                        if (destination === undefined) {
                            const view = where === 1
                                ? new Uint8Array(this.m_syncReplyArrayBuffer, 0, fastLen)
                                : (connectManager.takeSyncOverflow(clientId) ?? TaskManager.kEmptyPayload);
                            if ((ctrl & EnvelopeCtrl.Error) !== 0) {
                                const message = view.byteLength > 0
                                    ? TaskManager.kTextDecoder.decode(view)
                                    : `Remote request failed (flag=${flag})`;
                                throw new Error(message);
                            }
                            return view;
                        }
                        const replyFlag = (this.m_sendBuffer[4] |
                            (this.m_sendBuffer[5] << 8) |
                            (this.m_sendBuffer[6] << 16) |
                            (this.m_sendBuffer[7] << 24)) >>> 0;
                        let outPayload: Uint8Array;
                        if (where === 0) {
                            outPayload = fastLen === destination!.byteLength
                                ? destination!
                                : destination!.subarray(0, fastLen);
                        } else if (where === 1) {
                            outPayload = this.m_syncReplyBuffer.slice(0, fastLen);
                        } else {
                            outPayload = connectManager.takeSyncOverflow(clientId) ?? new Uint8Array(0);
                        }
                        return { type: EnvelopeType.Response, ctrl: ctrl & 0x0017, id, seq: 0, flag: replyFlag, payload: outPayload };
                    }
                }
            }

            const useFastBuffer = acquiredShared && totalLen <= this.m_sendBuffer.byteLength;
            const reqBuf = useFastBuffer ? this.m_sendBuffer : new Uint8Array(totalLen);
            const replyBuf = acquiredShared ? this.m_syncReplyBuffer : new Uint8Array(TaskManager.kSyncReplyBytes);
            if (!writeEnvelopeHeader(reqBuf, EnvelopeType.Request, replies.syncCtrl, id, 0, flag, payloadLen, version, currentWaitingCausalityId())) {
                return null;
            }
            if (payloadLen > 0) {
                reqBuf.set(payload, headerSize);
            }
            // 只有 undefined 表示当前入口不可用且尚未发送。0 表示失败，负值表示已收到溢出回复。
            // 后两种情况都不能换入口重发，业务操作可能已经执行。
            let written: number | undefined;
            if (useFastBuffer && this.m_syncSlotId > 0) {
                written = connectManager.sendSyncFast(clientId, totalLen, id, version, this.m_syncSlotId);
            }
            if (written === undefined) {
                written = connectManager.sendSyncInto(clientId, reqBuf, totalLen, replyBuf);
            }
            if (written === undefined) {
                const fallbackReply = connectManager.sendSync(clientId, reqBuf.subarray(0, totalLen));
                return fallbackReply !== null
                    ? this.decodeSyncResult(fallbackReply, fallbackReply.byteLength, version, id, flag, destination)
                    : null;
            }
            if (written > 0) {
                return this.decodeSyncResult(replyBuf, written, version, id, flag, destination);
            }
            if (written < 0) {
                const fullReply = connectManager.takeSyncOverflow(clientId);
                return fullReply !== null
                    ? this.decodeSyncResult(fullReply, fullReply.byteLength, version, id, flag, destination)
                    : null;
            }
            return null;
        } finally {
            syncState.depth--;
            syncState.dispatch = caller;
            syncState.waitingLo = prevWaitLo;
            syncState.waitingHi = prevWaitHi;
            syncState.waitingDirty = prevWaitDirty;
            replies.releaseSyncFast(id);
            if (acquiredShared) {
                this.m_syncInUse = false;
            }
        }
    }

    /** 同步等待时，异步请求延期，其他调用链的同步请求在进入业务前回错。 */
    private routeInbound(eventType: ETaskEventType, clientId: number, replies: TaskReplies, envelope: Required<IWireEnvelope>): void {
        const sync = (envelope.ctrl & EnvelopeCtrl.Sync) !== 0;
        if (sync && this.isWaitingSync() && envelope.causalityId !== currentWaitingCausalityId()) {
            // 不占用入站回复表，也不触发该任务的监听器。
            const busy = encodeEnvelope({
                version: envelope.version, type: EnvelopeType.Response, ctrl: EnvelopeCtrl.Error,
                id: envelope.id, seq: envelope.seq, causalityId: envelope.causalityId,
                flag: envelope.flag, payload: TaskManager.kBusy,
            });
            if (busy) this.m_application.connectManager().sendMsg(clientId, busy);
            return;
        }
        if (replies.syncFlag && (this.isWaitingSync() || this.m_work.size)) {
            let defer = !sync && (envelope.ctrl & EnvelopeCtrl.ExpectReply) !== 0;
            // 同一流或订阅的单向帧不得越过前序帧。同步步进则先派发它依赖的前序帧。
            if (!defer && this.m_work.size && eventType !== ETaskEventType.kTask) {
                for (const prior of Array.from(this.m_work)) {
                    if (typeof prior === "function" || !("envelope" in prior) || prior.replies !== replies ||
                        prior.eventType !== eventType || prior.envelope.id !== envelope.id) continue;
                    if (!sync) {
                        defer = true;
                        break;
                    }
                    if (this.m_work.delete(prior)) this.dispatchQueuedInbound(prior);
                    if (this.m_clients.get(clientId) !== replies) return;
                }
            }
            if (defer) {
                // 原始帧可能借用同步通道的缓冲区。
                envelope.payload = new Uint8Array(envelope.payload);
                this.enqueue({ clientId, replies, eventType, envelope });
                return;
            }
        }
        this.dispatchInboundWithErrorReply(eventType, clientId, envelope);
    }

    /** 数字连接 ID 可能复用，只有登记时的回复表仍生效才能向该连接交付。 */
    private dispatchQueuedInbound({ clientId, replies, eventType, envelope }: QueuedInbound): void {
        if (this.m_clients.get(clientId) === replies) {
            this.dispatchInboundWithErrorReply(eventType, clientId, envelope);
        }
    }

    /** 取消同时撤销已派发帧的回复资格和未派发帧，断连按原连接清理。 */
    private discardInbound(replies: TaskReplies, id = 0, seq = 0): void {
        if (id) replies.cancelInbound(id, seq);
        for (const work of this.m_work) {
            if (typeof work !== "function" && "envelope" in work && work.replies === replies &&
                (!id || work.envelope.id === id) && (!seq || work.envelope.seq === seq)) {
                this.m_work.delete(work);
            }
        }
    }

    /** 派发可能期望回执的入站帧；无处理器、抛错或同步重入期间未当场回包均自动回传 RESPONSE | ERROR */
    private dispatchInboundWithErrorReply(eventType: ETaskEventType, clientId: number, envelope: Required<IWireEnvelope>): void {
        // 收到 Host 的同步调用时，Client 自身的等待深度可能仍为零。
        const previous = syncState.dispatch;
        syncState.dispatch = envelope.causalityId;
        syncState.dispatchDepth++;
        try {
            this.dispatchInbound(eventType, clientId, envelope);
        } finally {
            syncState.dispatchDepth--;
            syncState.dispatch = previous;
        }
    }

    /** 一个消息只派发一次。适配器未监听该类别时，使用 ChannelClient 的全局处理器。 */
    private emitMessage(replies: TaskReplies, type: ETaskEventType, clientId: number, message: IRuntimeEnvelope): void {
        const local = replies.binding?.events;
        if (local?.listenerCount(type)) local.emit(type, message);
        else this.m_event.emit(type, clientId, message);
    }

    /** 对需要回复的帧先登记再调用业务代码，使监听器能在回调内立即回复或取消。 */
    private dispatchInbound(eventType: ETaskEventType, clientId: number, envelope: Required<IWireEnvelope>): void {
        const replies = this.m_clients.get(clientId);
        if (!replies) return;
        const expectReply = (envelope.ctrl & EnvelopeCtrl.ExpectReply) !== 0 && envelope.id !== 0;
        const reply = expectReply ? replies.beginInbound(envelope) : null;
        if (expectReply && !reply) return;
        const listeners = eventType === ETaskEventType.kEvent
            ? replies.binding?.subscriptions?.match(envelope.id, envelope.ctrl) : undefined;
        if (listeners) {
            const result = dispatchSubscription(listeners, businessEnvelope(envelope), !!reply && this.isWaitingSync());
            if (reply) {
                // 手动回复、取消、断连或相同键的新帧都会使本次回执资格失效。
                const finish = (payload: Uint8Array) => {
                    if (this.m_clients.get(clientId)?.owns(reply)) {
                        this.send(clientId, { type: EnvelopeType.Response, id: reply.id, seq: reply.seq, payload });
                    }
                };
                if (result instanceof Uint8Array) finish(result);
                else void result.then(finish, error => this.sendErrorReply(clientId, reply, error));
            }
            return;
        }
        if (!reply) {
            this.emitMessage(replies, eventType, clientId, businessEnvelope(envelope));
            return;
        }
        const local = replies.binding?.events;
        const events = local?.listenerCount(eventType) ? local : this.m_event;
        if (events.listenerCount(eventType) === 0) {
            this.sendErrorReply(clientId, reply, new Error("No handler registered"));
            return;
        }
        const message = businessEnvelope(envelope);
        const result = events === this.m_event
            ? events.emitCapturingError(eventType, clientId, message)
            : events.emitCapturingError(eventType, message);
        if (result.hasError) {
            this.sendErrorReply(clientId, reply, result.error);
        } else if (this.isWaitingSync() && replies.owns(reply)) {
            // 同步重入中无法等待当前线程的微任务或定时器。
            const reason = result.pendingPromises.length > 0
                ? "Async handler is not supported during synchronous reentrant wait; reply synchronously"
                : "Deferred reply is not supported during synchronous reentrant wait; reply synchronously";
            this.sendErrorReply(clientId, reply, new Error(reason));
        }
        for (const promise of result.pendingPromises) {
            promise.then(undefined, err => this.sendErrorReply(clientId, reply, err));
        }
    }

    /** 同一键可能已被新事件复用，只有原回调仍持有回复资格时才能自动回错。 */
    private sendErrorReply(clientId: number, reply: InboundReply, err: unknown): void {
        const { id, seq, flag } = reply;
        if (!this.m_clients.get(clientId)?.owns(reply)) {
            return;
        }
        const text = err instanceof Error ? (err.stack || err.message) : String(err);
        this.send(clientId, {
            type: EnvelopeType.Response, ctrl: EnvelopeCtrl.Error, id, seq, flag,
            payload: TaskManager.kTextEncoder.encode(text),
        });
    }

    /** 普通任务保留 Error 控制位，借用载荷的入口则将远端错误转为异常。 */
    private decodeSyncResult(
        frame: Uint8Array,
        frameLen: number,
        version: number,
        expectedId: number,
        flag: number,
        destination?: Uint8Array | null,
    ): Uint8Array | IRuntimeEnvelope | null {
        if (destination !== undefined) {
            const reply = decodeEnvelope(frameLen === frame.length ? frame : frame.subarray(0, frameLen));
            if (reply?.version !== version || reply.type !== EnvelopeType.Response || reply.id !== expectedId || reply.seq !== 0) {
                return null;
            }
            const length = reply.payload.length;
            if (destination && length <= destination.length) {
                destination.set(reply.payload);
                reply.payload = length === destination.length ? destination : destination.subarray(0, length);
            } else {
                // 共享接收区会在下一次同步调用时复用。
                reply.payload = new Uint8Array(reply.payload);
            }
            return businessEnvelope(reply);
        }
        const payload = readEnvelopePayload(frame, frameLen, EnvelopeType.Response, expectedId);
        if (payload === null || envelopePayloadVersion(frame) !== version || envelopePayloadSeq(frame) !== 0) {
            return null;
        }
        if ((envelopePayloadCtrl(frame) & EnvelopeCtrl.Error) !== 0) {
            const message = payload.byteLength > 0
                ? TaskManager.kTextDecoder.decode(payload)
                : `Remote request failed (flag=${flag})`;
            throw new Error(message);
        }
        return payload;
    }

    /** 由通道选择同步或异步等待。 */
    sendAuto(clientId: number, envelope: IRuntimeWaitOptions): Promise<IRuntimeEnvelope | null> {
        if (this.m_application.connectManager().shouldUseSync(clientId)) {
            return Promise.resolve(this.sendSync(clientId, envelope));
        }
        return this.sendAsync(clientId, envelope);
    }

    /* ============================== 分类派发监听（对齐 runtime） ============================== */

    /** 只列出已公开的适配器，过滤握手中的记录和按 ID 操作的裸通道。 */
    adapters(): RuntimeAdapter[] {
        const result: RuntimeAdapter[] = [];
        for (const { binding } of this.m_clients.values()) {
            if (binding?.state === "open") result.push(binding.adapter);
        }
        return result;
    }

    findAdapter(clientId: number): RuntimeAdapter | null {
        const binding = this.m_clients.get(clientId)?.binding;
        return binding?.state === "open" ? binding.adapter : null;
    }

    onAdapterOpen(fn: (adapter: RuntimeAdapter) => void): number {
        return this.m_event.on(ETaskEventType.kAdapterOpen, fn);
    }

    onAdapterClose(fn: (adapter: RuntimeAdapter) => void): number {
        return this.m_event.on(ETaskEventType.kAdapterClose, fn);
    }

    /** 监听客户端连接打开 */
    onOpen(func: (clientId: number) => void): number {
        return this.m_event.on(ETaskEventType.kOpen, func);
    }

    /** 监听客户端连接断开 */
    onClose(func: (clientId: number) => void): number {
        return this.m_event.on(ETaskEventType.kClose, func);
    }

    /** 监听入站任务请求帧（REQUEST） */
    onTask(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_event.on(ETaskEventType.kTask, func);
    }

    /** 监听入站流消息帧（STREAM） */
    onStream(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_event.on(ETaskEventType.kStream, func);
    }

    /** 监听入站事件帧（EVENT） */
    onEvent(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_event.on(ETaskEventType.kEvent, func);
    }

    /** 监听未被等待表消费的取消帧（CANCEL） */
    onCancel(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_event.on(ETaskEventType.kCancel, func);
    }

    /** 按监听 ID 注销事件监听 */
    off(listenerId: number): boolean {
        return this.m_event.removeListenerId(listenerId);
    }

    /** 监听未被等待表消费的回复帧（RESPONSE） */
    onReply(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_event.on(ETaskEventType.kReply, func);
    }

    /** 补全帧 id / seq，按连接已协商的版本编码 */
    private encode(version: number, envelope: IRuntimeSendOptions, replyCtrl: number, causalityId: bigint, queued = false): { id: number; seq: number; bytes: Uint8Array } | null {
        const payload = envelope.payload ?? TaskManager.kEmptyPayload;
        if (payload.byteLength > MAX_WIRE_FRAME_BYTES - envelopeHeaderSize(version)) {
            return null;
        }
        let ctrl = envelope.ctrl ?? EnvelopeCtrl.None;
        if (!Number.isInteger(ctrl) || ctrl < 0 || ctrl > 0xffff) {
            return null;
        }
        // 即使复用先前的信封，只有实际阻塞的入口能设置 Sync。
        ctrl = (ctrl & ~EnvelopeCtrl.Sync) | replyCtrl;
        const isStreamOrEvent = envelope.type === EnvelopeType.Stream || envelope.type === EnvelopeType.Event;
        const canAllocId =
            envelope.type === EnvelopeType.Request ||
            (isStreamOrEvent && (ctrl & EnvelopeCtrl.Open) !== 0);

        let id = 0;
        if (canAllocId) {
            if (envelope.id !== undefined && envelope.id !== 0) {
                if (!TaskManager.isValidBusinessOddId(envelope.id)) {
                    return null;
                }
                id = envelope.id;
                this.advanceTaskIdPast(id);
            } else {
                id = this.nextId();
            }
        } else if (envelope.id !== undefined && envelope.id !== 0) {
            if (isStreamOrEvent && (!Number.isSafeInteger(envelope.id) || envelope.id < 1 || envelope.id > TaskManager.kMaxBusinessTaskId)) {
                return null;
            }
            id = envelope.id;
        }
        if (id === 0) {
            return null;
        }

        let seq = 0;
        // 每次流或事件发送都需要单独匹配回复，显式序号和自动序号共用同一分配器。
        if (isStreamOrEvent) {
            if (envelope.seq !== undefined && envelope.seq !== 0) {
                if (!TaskManager.isValidBusinessOddId(envelope.seq)) {
                    return null;
                }
                seq = envelope.seq;
                this.advanceTaskIdPast(seq);
            } else {
                seq = this.nextId();
            }
        } else {
            seq = envelope.seq ?? 0;
        }

        // 排队帧需要持有自己的载荷。先发送前序帧时，通道重入也可能覆盖共享缓冲区。
        const ownBuffer = queued || (isStreamOrEvent && this.m_work.size > 0);
        const bytes = encodeEnvelope({
            version,
            type: envelope.type,
            ctrl,
            seq,
            id,
            causalityId,
            flag: envelope.flag ?? 0,
            payload,
        }, ownBuffer ? undefined : this.m_sendBuffer);

        if (bytes === null || bytes.byteLength > MAX_WIRE_FRAME_BYTES) {
            return null;
        }
        return { id, seq, bytes };
    }

    /** 取消回调与正常完成走同一队列，避免在同步等待中直接调用用户代码。 */
    private notifyCancelled(callbacks: ReplyCallback[]): void {
        for (const callback of callbacks) {
            this.complete(() => invokeListener(callback, [null]));
        }
    }
}

/** Promise 和回调共用同一份等待表。回调模式只在提交成功后触发。 */
export function requestAsync(
    tasks: TaskManager | null,
    clientId: number,
    message: IRuntimeWaitOptions | null,
    callback?: RuntimeAsyncCallback,
    onTaskId?: (id: number) => void,
): Promise<IRuntimeEnvelope | null> | boolean {
    if (!tasks || !message) return callback ? false : Promise.resolve(null);
    if (!callback) {
        return tasks.sendAsync(clientId, message, onTaskId);
    }
    const id = tasks.send(clientId, message, callback);
    if (id) onTaskId?.(id);
    return id !== 0;
}
