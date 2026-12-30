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
import type { IEnvelope } from "@rapidlink/envelope";
import { EEventState } from "@/event/event.manager";

/** 任务管理器内部派发事件类型 */
enum ETaskEventType {
    kOpen,
    kClose,
    kTask,
    kStream,
    kEvent,
    kCancel,
    kReply,
}

/** 同一 JS 线程中的所有 Runtime 共用阻塞深度，Worker 各自独立。 */
const syncStateKey = Symbol.for("rapidlink.client.syncState");
const scope = globalThis as Record<symbol, { depth: number; dispatchDepth: number }>;
const syncState = scope[syncStateKey] ??= { depth: 0, dispatchDepth: 0 };
syncState.dispatchDepth ??= 0;

interface QueuedSend {
    clientId: number;
    replies: TaskReplies;
    wait: AsyncWait;
    type: EnvelopeType;
    seq: number;
    bytes: Uint8Array;
}

interface QueuedInbound {
    clientId: number;
    replies: TaskReplies;
    eventType: ETaskEventType;
    envelope: Required<IEnvelope>;
}

type Completion = (destroying: boolean) => void;
type Work = QueuedSend | QueuedInbound | Completion;

/** 脚本端只管理当前连接的收发、回执和回调，跨插件调用顺序由宿主协调。 */
export class TaskManager extends Manager {

    /** 空载荷复用缓冲区，避免无载荷帧重复分配 */
    private static readonly kEmptyPayload: Uint8Array = new Uint8Array(0);
    private static readonly kTextEncoder: TextEncoder = new TextEncoder();
    private static readonly kTextDecoder: TextDecoder = new TextDecoder("utf-8", { fatal: false });

    /** 脚本端任务/流 ID 分配器（奇数步进 1, 3, 5...，上限 2^52-1，与宿主偶数号段及连接层控制 ID 段物理隔离） */
    private static readonly kMaxBusinessTaskId: number = 0x000fffffffffffff;
    private static readonly kMaxFrameBytes: number = 64 * 1024 * 1024;
    /** 与 common/sync-limits.h 一致，覆盖 Native、HTTP Wheel 和 WASM 同步入口。 */
    private static readonly kMaxSyncDepth: number = 64;
    private m_taskId: number = 1;

    private readonly m_clients = new Map<number, TaskReplies>();
    private readonly m_event = new EngineEvent();
    private readonly m_work = new Set<Work>();
    private m_scheduled?: () => void;

    private shouldDefer(): boolean {
        return syncState.depth > 0 || syncState.dispatchDepth > 0 || this.m_work.size > 0;
    }

    /** 等当前 JS 调用栈退出，不能在 sendSync 的 finally 中插入用户代码。 */
    private enqueue(work: Work): void {
        this.m_work.add(work);
        this.scheduleDrain();
    }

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

    private dispatchCompletion(fn: Completion, destroying: boolean): void {
        syncState.dispatchDepth++;
        try {
            fn(destroying);
        } finally {
            syncState.dispatchDepth--;
        }
    }

    private complete(fn: Completion): void {
        if (this.shouldDefer()) this.enqueue(fn);
        else this.dispatchCompletion(fn, false);
    }

    private sendQueued({ clientId, replies, wait, seq, bytes }: QueuedSend): void {
        if (this.m_clients.get(clientId) !== replies || replies.pending(wait.id, seq) !== wait) return;
        wait.queued = false;
        const sent = this.m_application.connectManager().sendMsg(clientId, bytes);
        if (!sent && replies.takeAsync(wait.id, seq, wait)) {
            if (wait.callback) this.notifyCancelled([wait.callback]);
            else this.complete(destroying => {
                if (destroying) return;
                this.m_event.emit(ETaskEventType.kCancel, clientId, {
                    version: replies.version, type: EnvelopeType.Cancel, ctrl: 0, id: wait.id, seq,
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

    /** 可复用的发送编码缓冲区与同步回复接收缓冲区（配合 m_syncInUse 支持重入安全） */
    private m_sendBuffer: Uint8Array = new Uint8Array(4096);
    private m_syncReplyBuffer: Uint8Array = new Uint8Array(64 * 1024);
    private m_syncInUse: boolean = false;
    private m_syncSlotId: number = 0;

    destroy(): void {
        // 预注册缓冲区由持有原生绑定的连接服务统一注销。
        this.m_syncSlotId = 0;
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

    private closeClient(clientId: number, exposed = false): void {
        const replies = this.m_clients.get(clientId);
        if (!replies) return;
        this.m_clients.delete(clientId);
        // 只撤销这条连接的收发帧。已匹配的完成通知保留在原位。
        for (const work of this.m_work) {
            if (typeof work !== "function" && work.replies === replies) this.m_work.delete(work);
        }
        const defer = this.shouldDefer();
        // 在执行任何用户代码前排好整个关闭序列，允许失败回调中再次关闭或销毁。
        for (const callback of replies.close()) {
            this.m_work.add(() => invokeListener(callback, [null]));
        }
        if (exposed) this.m_work.add(() => this.m_event.emit(ETaskEventType.kClose, clientId));
        if (defer) this.scheduleDrain();
        else this.drain();
    }

    /** 先准备收发状态，允许 onBeforeExpose 发起初始化请求。 */
    prepareClient(clientId: number, envelopeVersion: number, syncFlag = false): void {
        this.m_clients.set(clientId, new TaskReplies(envelopeVersion ?? envelopeProtoVersion(), syncFlag));
    }

    /** 注册底层连接桥接事件（连接打开、断开、收到二进制帧） */
    async init(): Promise<void> {
        const eventManager = this.m_application.eventManager();

        eventManager.on(EEventState.kScriptHostBridge_Open, (clientId: number) => {
            this.m_event.emit(ETaskEventType.kOpen, clientId);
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
                    if (replies.pending(envelope.id, seq)?.queued) break;
                    const waiting = replies.takeAsync(envelope.id, seq);
                    // decodeEnvelope 的 payload 可能借用通道缓冲区。
                    if (this.shouldDefer()) envelope.payload = new Uint8Array(envelope.payload);
                    this.complete(destroying => {
                        if (waiting?.callback) {
                            invokeListener(waiting.callback, [destroying ? null : envelope]);
                            return;
                        }
                        if (destroying) return;
                        // 正常关闭仍交付已匹配的 ExpectReply，不向复用同一 ID 的新连接投递。
                        const current = this.m_clients.get(clientId);
                        if (current === replies || (!current && waiting)) {
                            this.m_event.emit(ETaskEventType.kReply, clientId, envelope);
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
                        this.m_event.emit(ETaskEventType.kCancel, clientId, envelope);
                    }
                    break;
                }
            }
        });
    }

    private static isValidBusinessOddId(id: number): boolean {
        return Number.isSafeInteger(id) && id >= 1 && id <= TaskManager.kMaxBusinessTaskId && id % 2 === 1;
    }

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
    send(clientId: number, envelope: IEnvelope, callback?: (envelope: Required<IEnvelope> | null) => void): number {
        const replies = this.m_clients.get(clientId);
        if (!replies) {
            return 0;
        }
        const type = envelope.type;
        const expectReply = type !== EnvelopeType.Response && type !== EnvelopeType.Cancel &&
            (callback !== undefined || ((envelope.ctrl ?? 0) & EnvelopeCtrl.ExpectReply) !== 0);
        const queued = expectReply && this.shouldDefer();
        const encoded = this.encode(replies.version, envelope, expectReply ? EnvelopeCtrl.ExpectReply : EnvelopeCtrl.None, queued);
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
            if (callback) {
                this.notifyCancelled([callback]);
            }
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

    /** 异步发送一帧信封并 Promise 等待匹配 RESPONSE；发送失败、取消或断连时返回 null */
    sendAsync(clientId: number, envelope: IEnvelope): Promise<Required<IEnvelope> | null> {
        if (envelope.type === EnvelopeType.Cancel || envelope.type === EnvelopeType.Response) {
            this.send(clientId, envelope);
            return Promise.resolve(null);
        }
        return new Promise((resolve) => {
            const id = this.send(clientId, envelope, (reply: Required<IEnvelope> | null) => {
                resolve(reply);
            });
            if (id === 0) {
                resolve(null);
            }
        });
    }

    /** 当前是否处于同步阻塞请求等待栈中（重入事件回调内不可挂起微任务） */
    isWaitingSync(): boolean {
        return syncState.depth > 0;
    }

    /** 同步阻塞发送一帧信封并等待匹配 RESPONSE（CANCEL 与 RESPONSE 始终走单向发送并返回 null） */
    sendSync(clientId: number, envelope: IEnvelope): Required<IEnvelope> | null {
        if (envelope.type === EnvelopeType.Cancel || envelope.type === EnvelopeType.Response) {
            this.send(clientId, envelope);
            return null;
        }
        const replies = this.m_clients.get(clientId);
        if (!replies || syncState.depth >= TaskManager.kMaxSyncDepth) {
            return null;
        }
        const encoded = this.encode(replies.version, envelope, replies.syncCtrl);
        if (!encoded || !replies.acquireSync(encoded.id, encoded.seq)) {
            return null;
        }
        syncState.depth++;
        try {
            this.sendPrecedingFrames(clientId, envelope.type, encoded.id);
            const replyBytes = this.m_application.connectManager().sendSync(clientId, encoded.bytes);
            const reply = replyBytes !== null ? decodeEnvelope(replyBytes) : null;
            return reply?.version === replies.version && reply.type === EnvelopeType.Response && reply.id === encoded.id && reply.seq === encoded.seq
                ? reply : null;
        } finally {
            syncState.depth--;
            replies.releaseSync(encoded.id, encoded.seq);
        }
    }

    /**
     * 零对象分配热路径：同步发送 REQUEST(ExpectReply) 并直接返回回复负载的借用视图。
     * 返回视图仅在下一次同线程同步调用前有效，调用方应立即同步解析；支持 >64 KiB 溢出与嵌套同步事件重入。
     */
    sendRequestSync(clientId: number, flag: number, payload: Uint8Array): Uint8Array | null {
        const replies = this.m_clients.get(clientId);
        if (!replies || syncState.depth >= TaskManager.kMaxSyncDepth) {
            return null;
        }
        const payloadLen = payload.byteLength;
        const version = replies.version;
        const headerSize = envelopeHeaderSize(version);
        const totalLen = headerSize + payloadLen;
        if (headerSize === 0 || totalLen > TaskManager.kMaxFrameBytes) {
            return null;
        }
        const id = this.nextId();
        if (!replies.acquireSync(id)) {
            return null;
        }

        const acquiredShared = !this.m_syncInUse;
        const useFastBuffer = acquiredShared && totalLen <= this.m_sendBuffer.byteLength;
        let reqBuf: Uint8Array;
        let replyBuf: Uint8Array;
        if (acquiredShared) {
            this.m_syncInUse = true;
            reqBuf = useFastBuffer ? this.m_sendBuffer : new Uint8Array(totalLen);
            replyBuf = this.m_syncReplyBuffer;
        } else {
            reqBuf = new Uint8Array(totalLen);
            replyBuf = new Uint8Array(64 * 1024);
        }

        syncState.depth++;
        try {
            if (!writeEnvelopeHeader(reqBuf, EnvelopeType.Request, replies.syncCtrl, id, 0, flag, payloadLen, version)) {
                return null;
            }
            if (payloadLen > 0) {
                reqBuf.set(payload, headerSize);
            }
            const connectManager = this.m_application.connectManager();
            let written: number | undefined;
            if (useFastBuffer) {
                if (this.m_syncSlotId === 0) {
                    this.m_syncSlotId = connectManager.registerSyncBuffers(this.m_sendBuffer, this.m_syncReplyBuffer);
                }
                if (this.m_syncSlotId > 0) {
                    written = connectManager.sendSyncFast(clientId, totalLen, id, version, this.m_syncSlotId);
                }
            }
            if (written === undefined) {
                written = connectManager.sendSyncInto(clientId, reqBuf, totalLen, replyBuf);
            }
            if (written === undefined) {
                const fallbackReply = connectManager.sendSync(clientId, reqBuf.subarray(0, totalLen));
                return fallbackReply !== null
                    ? this.unwrapSyncReplyPayload(fallbackReply, fallbackReply.byteLength, version, id, flag)
                    : null;
            }
            if (written > 0) {
                return this.unwrapSyncReplyPayload(replyBuf, written, version, id, flag);
            }
            if (written < 0) {
                const fullReply = connectManager.takeSyncOverflow(clientId);
                return fullReply !== null
                    ? this.unwrapSyncReplyPayload(fullReply, fullReply.byteLength, version, id, flag)
                    : null;
            }
            return null;
        } finally {
            syncState.depth--;
            replies.releaseSync(id);
            if (acquiredShared) {
                this.m_syncInUse = false;
            }
        }
    }

    /** 同步等待中延期独立的异步回执请求，旧端保持原有重入规则。 */
    private routeInbound(eventType: ETaskEventType, clientId: number, replies: TaskReplies, envelope: Required<IEnvelope>): void {
        const sync = (envelope.ctrl & EnvelopeCtrl.Sync) !== 0;
        envelope.ctrl &= ~EnvelopeCtrl.Sync;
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
    private dispatchInboundWithErrorReply(eventType: ETaskEventType, clientId: number, envelope: Required<IEnvelope>): void {
        // 收到 Host 的同步调用时，Client 自身的等待深度可能仍为零。
        syncState.dispatchDepth++;
        try {
            this.dispatchInbound(eventType, clientId, envelope);
        } finally {
            syncState.dispatchDepth--;
        }
    }

    private dispatchInbound(eventType: ETaskEventType, clientId: number, envelope: Required<IEnvelope>): void {
        const expectReply = (envelope.ctrl & EnvelopeCtrl.ExpectReply) !== 0 && envelope.id !== 0;
        if (!expectReply) {
            this.m_event.emit(eventType, clientId, envelope);
            return;
        }
        const replies = this.m_clients.get(clientId);
        const reply = replies?.beginInbound(envelope);
        if (!reply) {
            return;
        }
        if (this.m_event.listenerCount(eventType) === 0) {
            this.sendErrorReply(clientId, reply, new Error("No handler registered"));
            return;
        }
        const result = this.m_event.emitCapturingError(eventType, clientId, envelope);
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

    private unwrapSyncReplyPayload(frame: Uint8Array, frameLen: number, version: number, expectedId: number, flag: number): Uint8Array | null {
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

    /** 由通道选择同步或异步入口，控制帧由各入口按单向发送处理。 */
    sendAuto(clientId: number, envelope: IEnvelope): Promise<Required<IEnvelope> | null> {
        if (this.m_application.connectManager().shouldUseSync(clientId)) {
            return Promise.resolve(this.sendSync(clientId, envelope));
        }
        return this.sendAsync(clientId, envelope);
    }

    /* ============================== 分类派发监听（对齐 runtime） ============================== */

    /** 监听客户端连接打开 */
    onOpen(func: (clientId: number) => void): number {
        return this.m_event.on(ETaskEventType.kOpen, func);
    }

    /** 监听客户端连接断开 */
    onClose(func: (clientId: number) => void): number {
        return this.m_event.on(ETaskEventType.kClose, func);
    }

    /** 监听入站任务请求帧（REQUEST） */
    onTask(func: (clientId: number, envelope: Required<IEnvelope>) => void): number {
        return this.m_event.on(ETaskEventType.kTask, func);
    }

    /** 监听入站流消息帧（STREAM） */
    onStream(func: (clientId: number, envelope: Required<IEnvelope>) => void): number {
        return this.m_event.on(ETaskEventType.kStream, func);
    }

    /** 监听入站事件帧（EVENT） */
    onEvent(func: (clientId: number, envelope: Required<IEnvelope>) => void): number {
        return this.m_event.on(ETaskEventType.kEvent, func);
    }

    /** 监听未被等待表消费的取消帧（CANCEL） */
    onCancel(func: (clientId: number, envelope: Required<IEnvelope>) => void): number {
        return this.m_event.on(ETaskEventType.kCancel, func);
    }

    /** 按监听 ID 注销事件监听 */
    off(listenerId: number): boolean {
        return this.m_event.removeListenerId(listenerId);
    }

    /** 监听未被等待表消费的回复帧（RESPONSE） */
    onReply(func: (clientId: number, envelope: Required<IEnvelope>) => void): number {
        return this.m_event.on(ETaskEventType.kReply, func);
    }

    /** 补全帧 id / seq，按连接已协商的版本编码 */
    private encode(version: number, envelope: IEnvelope, replyCtrl: number, queued = false): { id: number; seq: number; bytes: Uint8Array } | null {
        const payload = envelope.payload ?? TaskManager.kEmptyPayload;
        if (payload.byteLength > TaskManager.kMaxFrameBytes - envelopeHeaderSize(version)) {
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
            flag: envelope.flag ?? 0,
            payload,
        }, ownBuffer ? undefined : this.m_sendBuffer);

        if (bytes === null || bytes.byteLength > TaskManager.kMaxFrameBytes) {
            return null;
        }
        return { id, seq, bytes };
    }

    private notifyCancelled(callbacks: ReplyCallback[]): void {
        for (const callback of callbacks) {
            this.complete(() => invokeListener(callback, [null]));
        }
    }
}
