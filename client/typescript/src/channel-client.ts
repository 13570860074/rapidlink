import { ClientBase } from "./application/client-base";
import type { Application } from "./application/application";
import type { ConnectManager } from "./connection/connect.manager";
import type { EventManager } from "./event/event.manager";
import type { TaskManager } from "./task/task.manager";
import type { ReplyCallback } from "./task/task-replies";
import type { IConnectChannelOptions, IRunHostApp } from "./types/host";
import type { IRuntimeEnvelope, IRuntimeSendOptions, IRuntimeWaitOptions } from "./types/message";
import { openChannel } from "./connection/open-channel";

/** 高级入口。自定义传输、协议调试和需要显式连接 ID 的程序可直接操作通道。 */
export class ChannelClient extends ClientBase {
    /** 获取底层应用容器实例 */
    application(): Application {
        return this.m_application;
    }

    /** 获取连接管理器 */
    connectManager(): ConnectManager {
        return this.m_application.connectManager();
    }

    /** 获取任务调度管理器 */
    taskManager(): TaskManager {
        return this.m_application.taskManager();
    }

    /** 获取内部事件管理器 */
    eventManager(): EventManager {
        return this.m_application.eventManager();
    }

    /**
     * 建立到指定端口的信封通道连接。
     * 第三参数可传连接配置对象（含 metadata / onBeforeExpose）或直接传 onBeforeExpose 函数。
     * 连接成功时先触发 onOpen，再回传连接信息。握手失败、钩子拒绝或回调期间关闭均返回 (0, null)。
     */
    connectChannel(
        port: number,
        callback: (clientId: number, app: IRunHostApp | null) => void,
        optionsOrBeforeExpose?: IConnectChannelOptions | ((clientId: number, app: IRunHostApp) => boolean),
    ): void {
        openChannel(this.m_application, port, callback, optionsOrBeforeExpose);
    }

    /** 等待连接结果。失败时 clientId 为 0，app 为 null。 */
    connectChannelAsync(port: number, optionsOrBeforeExpose?: IConnectChannelOptions | ((clientId: number, app: IRunHostApp) => boolean)): Promise<{ clientId: number; app: IRunHostApp | null }> {
        return new Promise((resolve) => {
            this.connectChannel(port, (clientId, app) => resolve({ clientId, app }), optionsOrBeforeExpose);
        });
    }

    /** 关闭指定客户端连接通道 */
    closeChannel(clientId: number): void {
        this.m_application.connectManager().closeChannel(clientId);
    }

    /** 增加指定通道的事件循环保活引用计数 */
    refChannel(clientId: number): void {
        this.m_application.connectManager().refChannel(clientId);
    }

    /** 减少指定通道的事件循环保活引用计数 */
    unrefChannel(clientId: number): void {
        this.m_application.connectManager().unrefChannel(clientId);
    }

    /** 查询指定连接是否已启用共享内存/SAB 加速通道 */
    isFastChannel(clientId: number): boolean {
        return this.m_application.connectManager().isFastChannel(clientId);
    }

    /** 查询当前连接是否支持显式同步发送，独立于 sendAuto 的选择策略。 */
    supportsSync(clientId: number): boolean {
        return this.m_application.connectManager().supportsSync(clientId);
    }

    /** 查询当前线程是否正处于同步阻塞请求等待栈中 */
    isWaitingSync(): boolean {
        return this.m_application.taskManager().isWaitingSync();
    }

    /** 分配下一个奇数任务/流 ID */
    nextId(): number {
        return this.m_application.taskManager().nextId();
    }

    /** 发送一帧，成功返回非零 ID，失败返回 0。回复或取消使用此重载。 */
    send(clientId: number, envelope: IRuntimeSendOptions): number;
    send(clientId: number, envelope: IRuntimeWaitOptions, callback?: ReplyCallback): number;
    send(clientId: number, envelope: IRuntimeSendOptions, callback?: ReplyCallback): number {
        return this.m_application.taskManager().send(clientId, envelope, callback);
    }

    /** 异步发送一帧信封并等待匹配 RESPONSE */
    sendAsync(clientId: number, envelope: IRuntimeWaitOptions): Promise<IRuntimeEnvelope | null> {
        return this.m_application.taskManager().sendAsync(clientId, envelope);
    }

    /** 等待匹配的回复，同一调用链的反调可能在本方法返回前进入业务监听器。 */
    sendSync(clientId: number, envelope: IRuntimeWaitOptions): IRuntimeEnvelope | null {
        return this.m_application.taskManager().sendSync(clientId, envelope);
    }

    /** 同步发送普通请求。返回的字节视图可能在下一次同步调用时被覆盖，需保留时请立即复制。错误回复会抛出异常。 */
    sendRequestSync(clientId: number, flag: number, payload: Uint8Array): Uint8Array | null {
        return this.m_application.taskManager().sendRequestSync(clientId, flag, payload);
    }

    /** 按通道策略选择等待方式。返回值始终是 Promise，选中同步路径时会先阻塞再返回。 */
    sendAuto(clientId: number, envelope: IRuntimeWaitOptions): Promise<IRuntimeEnvelope | null> {
        return this.m_application.taskManager().sendAuto(clientId, envelope);
    }

    /** 监听通道连接建立 */
    onOpen(func: (clientId: number) => void): number {
        return this.m_application.taskManager().onOpen(func);
    }

    /** 监听通道连接断开 */
    onClose(func: (clientId: number) => void): number {
        return this.m_application.taskManager().onClose(func);
    }

    /** 监听宿主发来的普通请求帧（REQUEST） */
    onTask(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_application.taskManager().onTask(func);
    }

    /** 监听宿主发来的流消息帧（STREAM） */
    onStream(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_application.taskManager().onStream(func);
    }

    /** 监听宿主发来的事件。返回本地监听 ID，供 off 使用。远端订阅 ID 来自发送订阅帧时返回的消息 ID。 */
    onEvent(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_application.taskManager().onEvent(func);
    }

    /** 监听未被等待表消费的取消帧（CANCEL） */
    onCancel(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_application.taskManager().onCancel(func);
    }

    /** 监听未被等待表消费的兜底回复帧（RESPONSE） */
    onReply(func: (clientId: number, envelope: IRuntimeEnvelope) => void): number {
        return this.m_application.taskManager().onReply(func);
    }

    /** 按监听 ID 注销通过 onOpen..onReply 注册的事件监听 */
    off(listenerId: number): boolean {
        return this.m_application.taskManager().off(listenerId);
    }
}
