import { Manager } from "../application/manager";
import { EngineEvent } from "@/utils/event";
import {
    EnvelopeCtrl,
    EnvelopeType,
    decodeEnvelope,
    encodeEnvelope,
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

/** 挂起等待单次回复的任务项 */
interface IWaitTask {
    taskId: number;
    callback: (envelope: Required<IEnvelope> | null) => void;
}

/**
 * 任务调度管理器（与 runtime 的 FTaskManager 镜像对称）：
 * - 维护单一待回复等待表（m_waitTasks）并按消息类型路由；
 * - 对外提供 send / sendAsync / sendSync 三套发送原语。
 */
export class TaskManager extends Manager {

    /** 空载荷复用缓冲区，避免无载荷帧重复分配 */
    private static readonly kEmptyPayload: Uint8Array = new Uint8Array(0);

    /** 脚本端任务/流 ID 分配器（奇数步进 1, 3, 5...，与宿主偶数号段隔离） */
    private m_taskId: number = 1;

    /** 普通请求按 id 索引，流和事件按 id、seq 联合索引。 */
    private m_waitTasks = new Map<number, Map<number | string, IWaitTask>>();

    /** 分类派发事件总线 */
    private m_event: EngineEvent = new EngineEvent();

    /** 已连接客户端协商的协议版本表：clientId -> envelopeVersion */
    private m_clientVersions: Map<number, number> = new Map();
    private m_cachedVersionClientId: number = 0;
    private m_cachedVersion: number = envelopeProtoVersion();

    /** 可复用的发送编码缓冲区与同步回复接收缓冲区（配合 m_syncInUse 支持重入安全） */
    private m_sendBuffer: Uint8Array = new Uint8Array(4096);
    private m_syncReplyBuffer: Uint8Array = new Uint8Array(64 * 1024);
    private m_syncInUse: boolean = false;
    private m_syncBuffersRegistered: boolean = false;

    /** 当前线程处于同步请求阻塞等待栈的嵌套深度 */
    private m_syncWaitDepth: number = 0;

    /** 存在待回复的异步任务时维持 Node 事件循环活跃，全部完成后立即释放 */
    private m_waitKeepAliveTimer: ReturnType<typeof setInterval> | null = null;

    private updateWaitKeepAlive(): void {
        if (this.m_waitTasks.size > 0) {
            if (this.m_waitKeepAliveTimer === null) {
                this.m_waitKeepAliveTimer = setInterval(() => {
                    /** 仅用于在等待原生异步回复期间维持事件循环 */
                }, 60000);
            }
            return;
        }
        if (this.m_waitKeepAliveTimer !== null) {
            clearInterval(this.m_waitKeepAliveTimer);
            this.m_waitKeepAliveTimer = null;
        }
    }

    destroy(): void {
        if (this.m_syncBuffersRegistered) {
            this.m_application.connectManager().registerSyncBuffers(null, null);
            this.m_syncBuffersRegistered = false;
        }
        this.m_event.removeAllListeners();
        this.m_clientVersions.clear();
        this.m_cachedVersionClientId = 0;
        for (const clientId of Array.from(this.m_waitTasks.keys())) {
            this.cancelWaitTasks(clientId);
        }
    }

    /** 注册底层连接桥接事件（连接打开、断开、收到二进制帧） */
    async init(): Promise<void> {
        const eventManager = this.m_application.eventManager();

        // 连接建立：记录对端协议版本并通知上层
        eventManager.on(EEventState.kScriptHostBridge_Open, (clientId: number, envelopeVersion: number) => {
            this.m_clientVersions.set(clientId, Math.min(envelopeProtoVersion(), envelopeVersion));
            this.m_cachedVersionClientId = 0;
            this.m_event.emit(ETaskEventType.kOpen, clientId);
        });

        // 连接断开：取消该客户端全部挂起等待项并清理版本记录
        eventManager.on(EEventState.kScriptHostBridge_Close, (clientId: number) => {
            this.m_clientVersions.delete(clientId);
            if (this.m_cachedVersionClientId === clientId) {
                this.m_cachedVersionClientId = 0;
            }
            this.cancelWaitTasks(clientId);
            this.m_event.emit(ETaskEventType.kClose, clientId);
        });

        // 收到二进制帧：解码信封并按消息类型互斥派发（与 runtime::FTaskManager::implement 镜像）
        eventManager.on(EEventState.kScriptHostBridge_RecvMsg, (clientId: number, data: Uint8Array) => {
            if (data === null) {
                return;
            }
            const envelope = decodeEnvelope(data);
            if (envelope === null) {
                return;
            }

            const seq = envelope.seq;
            switch (envelope.type) {
                case EnvelopeType.Request:
                    this.m_event.emit(ETaskEventType.kTask, clientId, envelope);
                    break;
                case EnvelopeType.Response: {
                    // 优先消费匹配的等待回调，未命中则作为兜底回复派发
                    const waiting = this.takeWaitTask(clientId, envelope.id, seq);
                    if (waiting !== undefined) {
                        this.notifyWaitTask(waiting, envelope);
                        break;
                    }
                    this.m_event.emit(ETaskEventType.kReply, clientId, envelope);
                    break;
                }
                case EnvelopeType.Stream:
                    this.m_event.emit(ETaskEventType.kStream, clientId, envelope);
                    break;
                case EnvelopeType.Event:
                    this.m_event.emit(ETaskEventType.kEvent, clientId, envelope);
                    break;
                case EnvelopeType.Cancel:
                    // 若存在匹配等待项则通知其取消，否则透传给取消监听器
                    if (!this.cancelWaitTasks(clientId, envelope.id, seq)) {
                        this.m_event.emit(ETaskEventType.kCancel, clientId, envelope);
                    }
                    break;
            }
        });
    }

    /** 分配下一个奇数任务/流 ID（溢出安全整数上限后回绕至 1） */
    nextId(): number {
        const id = this.m_taskId;
        const next = id + 2;
        this.m_taskId = next <= Number.MAX_SAFE_INTEGER ? next : 1;
        return id;
    }

    /* ============================== 协议发送三原语（对齐 runtime） ============================== */

    /** 发送一帧信封（传入 callback 时注册单次回复回调）；成功返回使用的 id，失败返回 0 */
    send(clientId: number, envelope: IEnvelope, callback?: (envelope: Required<IEnvelope> | null) => void): number {
        const encoded = this.encode(clientId, envelope);
        if (encoded === null) {
            return 0;
        }
        const { id, seq, bytes } = encoded;
        const connectManager = this.m_application.connectManager();

        if (envelope.type === EnvelopeType.Cancel) {
            // 发送后再回调，避免重入时覆盖发送缓冲区。
            const sent = connectManager.sendMsg(clientId, bytes);
            this.cancelWaitTasks(clientId, id, seq);
            if (callback) {
                this.notifyWaitTask({ taskId: id, callback }, null);
            }
            return sent ? id : 0;
        }
        if (!callback) {
            return connectManager.sendMsg(clientId, bytes) ? id : 0;
        }

        const key = this.waitKey(id, seq);
        let waits = this.m_waitTasks.get(clientId);
        if (waits === undefined) {
            waits = new Map();
            this.m_waitTasks.set(clientId, waits);
        } else if (waits.has(key)) {
            return 0;
        }
        const waiting = { taskId: id, callback };
        waits.set(key, waiting);
        this.updateWaitKeepAlive();
        if (!connectManager.sendMsg(clientId, bytes)) {
            if (waits.get(key) === waiting) {
                this.takeWaitTask(clientId, id, seq);
            }
            return 0;
        }
        return id;
    }

    /** 异步发送一帧信封并 Promise 等待匹配 RESPONSE；发送失败、取消或断连时返回 null */
    sendAsync(clientId: number, envelope: IEnvelope): Promise<Required<IEnvelope> | null> {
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
        return this.m_syncWaitDepth > 0;
    }

    /** 同步阻塞发送一帧信封并等待匹配 RESPONSE（仅原生通道支持） */
    sendSync(clientId: number, envelope: IEnvelope): Required<IEnvelope> | null {
        if (envelope.type === EnvelopeType.Cancel) {
            this.send(clientId, envelope);
            return null;
        }
        const encoded = this.encode(clientId, envelope);
        if (encoded === null) {
            return null;
        }
        this.m_syncWaitDepth++;
        try {
            const replyBytes = this.m_application.connectManager().sendSync(clientId, encoded.bytes);
            const reply = replyBytes !== null ? decodeEnvelope(replyBytes) : null;
            return reply?.type === EnvelopeType.Response ? reply : null;
        } finally {
            this.m_syncWaitDepth--;
        }
    }

    /**
     * 零对象分配热路径：同步发送 REQUEST(ExpectReply) 并直接返回回复负载的借用视图。
     * 返回视图仅在下一次同线程同步调用前有效，调用方应立即同步解析；支持 >64 KiB 溢出与嵌套同步事件重入。
     */
    sendRequestSync(clientId: number, flag: number, payload: Uint8Array): Uint8Array | null {
        const id = this.nextId();
        const version = this.negotiatedVersion(clientId);
        const payloadLen = payload.byteLength;
        const totalLen = 32 + payloadLen;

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

        this.m_syncWaitDepth++;
        try {
            if (!writeEnvelopeHeader(reqBuf, EnvelopeType.Request, EnvelopeCtrl.ExpectReply, id, 0, flag, payloadLen, version)) {
                return null;
            }
            if (payloadLen > 0) {
                reqBuf.set(payload, 32);
            }
            const connectManager = this.m_application.connectManager();
            let written: number | undefined;
            if (useFastBuffer) {
                if (!this.m_syncBuffersRegistered) {
                    this.m_syncBuffersRegistered = connectManager.registerSyncBuffers(this.m_sendBuffer, this.m_syncReplyBuffer);
                }
                if (this.m_syncBuffersRegistered) {
                    written = connectManager.sendSyncFast(clientId, totalLen, id, version);
                }
            }
            if (written === undefined) {
                written = connectManager.sendSyncInto(clientId, reqBuf, totalLen, replyBuf);
            }
            if (written === undefined) {
                const fallbackReply = connectManager.sendSync(clientId, reqBuf.subarray(0, totalLen));
                return fallbackReply !== null
                    ? readEnvelopePayload(fallbackReply, fallbackReply.byteLength, EnvelopeType.Response, id)
                    : null;
            }
            if (written > 0) {
                return readEnvelopePayload(replyBuf, written, EnvelopeType.Response, id);
            }
            if (written < 0) {
                const fullReply = connectManager.takeSyncOverflow(clientId);
                return fullReply !== null
                    ? readEnvelopePayload(fullReply, fullReply.byteLength, EnvelopeType.Response, id)
                    : null;
            }
            return null;
        } finally {
            this.m_syncWaitDepth--;
            if (acquiredShared) {
                this.m_syncInUse = false;
            }
        }
    }

    /** 获取指定客户端的协商 Envelope 协议版本（单槽内联缓存） */
    private negotiatedVersion(clientId: number): number {
        if (clientId !== 0 && clientId === this.m_cachedVersionClientId) {
            return this.m_cachedVersion;
        }
        const version = this.m_clientVersions.get(clientId);
        if (version === undefined) {
            return envelopeProtoVersion();
        }
        this.m_cachedVersionClientId = clientId;
        this.m_cachedVersion = version;
        return version;
    }

    /** 智能发送一帧信封并等待匹配 RESPONSE：加速通道激活时走同步快路径，否则自动降级为异步等待 */
    sendAuto(clientId: number, envelope: IEnvelope): Promise<Required<IEnvelope> | null> {
        if (this.m_application.connectManager().isFastChannel(clientId)) {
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

    /** 监听未被等待表消费的回复帧（RESPONSE） */
    onReply(func: (clientId: number, envelope: Required<IEnvelope>) => void): number {
        return this.m_event.on(ETaskEventType.kReply, func);
    }

    /* ============================== 内部编解码与等待表清理 ============================== */

    /** 补全帧 id / seq、协商协议版本并编码为二进制字节流 */
    private encode(clientId: number, envelope: IEnvelope): { id: number; seq: number; bytes: Uint8Array } | null {
        const ctrl = envelope.ctrl ?? EnvelopeCtrl.None;
        const isStreamOrEvent = envelope.type === EnvelopeType.Stream || envelope.type === EnvelopeType.Event;
        const canAllocId =
            envelope.type === EnvelopeType.Request ||
            (isStreamOrEvent && (ctrl & EnvelopeCtrl.Open) !== 0);

        const id = envelope.id !== undefined && envelope.id !== 0 ? envelope.id : (canAllocId ? this.nextId() : 0);
        if (id === 0) {
            return null;
        }
        const seq = isStreamOrEvent
            ? (envelope.seq !== undefined && envelope.seq !== 0 ? envelope.seq : this.nextId())
            : (envelope.seq ?? 0);

        const bytes = encodeEnvelope({
            version: envelope.version ?? this.negotiatedVersion(clientId),
            type: envelope.type,
            ctrl,
            seq,
            id,
            flag: envelope.flag ?? 0,
            payload: envelope.payload ?? TaskManager.kEmptyPayload,
        }, this.m_sendBuffer);

        return bytes !== null ? { id, seq, bytes } : null;
    }

    private waitKey(id: number, seq: number): number | string {
        return seq === 0 ? id : `${id}:${seq}`;
    }

    private takeWaitTask(clientId: number, taskId: number, seq: number): IWaitTask | undefined {
        const waits = this.m_waitTasks.get(clientId);
        const key = this.waitKey(taskId, seq);
        const waiting = waits?.get(key);
        if (waiting !== undefined) {
            waits.delete(key);
            if (waits.size === 0) {
                this.m_waitTasks.delete(clientId);
                this.updateWaitKeepAlive();
            }
        }
        return waiting;
    }

    private notifyWaitTask(waiting: IWaitTask, envelope: Required<IEnvelope> | null): void {
        try {
            waiting.callback(envelope);
        } catch {
            // 单个业务回调异常不影响其他等待项。
        }
    }

    /** 先摘除再回调。断开取消整个客户端，seq 为 0 取消整个任务。 */
    private cancelWaitTasks(clientId: number, taskId: number = 0, seq: number = 0): boolean {
        const waits = this.m_waitTasks.get(clientId);
        if (waits === undefined) {
            return false;
        }
        if (seq !== 0) {
            const waiting = this.takeWaitTask(clientId, taskId, seq);
            if (waiting === undefined) {
                return false;
            }
            this.notifyWaitTask(waiting, null);
            return true;
        }

        if (taskId === 0) {
            this.m_waitTasks.delete(clientId);
            this.updateWaitKeepAlive();
            for (const waiting of waits.values()) {
                this.notifyWaitTask(waiting, null);
            }
            return true;
        }

        const matched: IWaitTask[] = [];
        for (const [key, item] of waits) {
            if (item.taskId === taskId) {
                waits.delete(key);
                matched.push(item);
            }
        }
        if (waits.size === 0) {
            this.m_waitTasks.delete(clientId);
            this.updateWaitKeepAlive();
        }
        for (const waiting of matched) {
            this.notifyWaitTask(waiting, null);
        }
        return matched.length > 0;
    }
}
