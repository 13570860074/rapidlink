import type { IClientHandshakeIdentity, IConnectedHostApp } from "@/types/host";
import { EngineEvent } from "@/utils/event";
import { ConnectService, type ChannelBindCallback } from "../connect.service";
import { ClientHandshake } from "../handshake";
import { HttpWheelClient } from "./http-wheel.client";
import { WebSocketClient } from "./websocket.client";

enum EHostEvent {
    kClose,
    kMsg,
}

interface IBrowserHostSession {
    socket: WebSocketClient;
    event: EngineEvent;
    wheel: HttpWheelClient | null;
}

export class BrowserConnectService extends ConnectService {

    private readonly m_sessions: Map<number, IBrowserHostSession> = new Map();

    hasClient(clientId: number): boolean {
        return this.m_sessions.has(clientId);
    }

    private closeHost(clientId: number): void {
        const session = this.m_sessions.get(clientId);
        if (session === undefined) {
            return;
        }
        this.m_sessions.delete(clientId);
        session.wheel?.close();
        session.event.emit(EHostEvent.kClose);
        session.event.removeAllListeners();
    }

    async init(): Promise<boolean> {
        return true;
    }

    /** 销毁全部连接与关联轮询会话 */
    destroy(): void {
        this.cancelPendingBinds();
        for (const session of this.m_sessions.values()) {
            session.wheel?.close();
            session.socket.removeAllListeners();
            session.socket.close();
            session.event.removeAllListeners();
        }
        this.m_sessions.clear();
    }

    /** 向宿主发送消息（同步轮询激活期间自动转入轮询发送队列，保证重入响应在主线程阻塞期即时冲刷） */
    sendMsg(clientId: number, data: Uint8Array): boolean {
        const session = this.m_sessions.get(clientId);
        if (session === undefined) {
            return false;
        }
        if (session.wheel !== null && session.wheel.isSyncActive()) {
            return session.wheel.enqueueOutbound(data);
        }
        session.socket.send(data);
        return true;
    }

    /** 通过独立隔离的 HTTP 长轮询客户端执行同步阻塞收发（支持双向与多层嵌套同步） */
    sendSync(clientId: number, data: Uint8Array): Uint8Array | null {
        return this.m_sessions.get(clientId)?.wheel?.sendSync(data) ?? null;
    }

    /** 浏览器纯 WebSocket 后端无共享内存加速通道（sendAuto 默认走非阻塞异步 WebSocket） */
    isFastChannel(_clientId: number): boolean {
        return false;
    }

    override supportsSync(clientId: number): boolean {
        return typeof XMLHttpRequest === "function" && this.m_sessions.get(clientId)?.wheel != null;
    }

    /** 监听宿主入站二进制帧 */
    onMsg(clientId: number, func: (data: Uint8Array) => void): void {
        this.m_sessions.get(clientId)?.event.on(EHostEvent.kMsg, func);
    }

    /** 监听宿主断开事件 */
    onClose(clientId: number, func: () => void): void {
        this.m_sessions.get(clientId)?.event.on(EHostEvent.kClose, func);
    }

    /** 绑定宿主 WebSocket 通道并在正式连接上按服务端下发的 clientId 初始化 HTTP 同步轮询客户端 */
    bindChannel(
        port: number,
        func: ChannelBindCallback,
        probe: boolean = false,
        identity?: IClientHandshakeIdentity,
    ): void {
        let app: IConnectedHostApp | null = null;
        let remoteClientId = 0;
        const socket = new WebSocketClient();
        const handshake = new ClientHandshake(identity, frame => socket.send(frame));

        const finishBind = () => {
            if (!this.m_pendingBinds.delete(finishBind)) {
                return;
            }
            clearTimeout(timer);
            socket.removeAllListeners();

            if (app !== null) {
                const id = socket.id();
                const event = new EngineEvent();
                const wheel = (!probe && remoteClientId > 0)
                    ? new HttpWheelClient(port, remoteClientId, frame => socket.send(frame), () => this.closeChannel(id))
                    : null;
                wheel?.setInboundHandler((frame: Uint8Array) => {
                    event.emit(EHostEvent.kMsg, frame);
                });

                this.m_sessions.set(id, { socket, event, wheel });
                socket.onRecvBinaryMsg((data: Uint8Array) => {
                    event.emit(EHostEvent.kMsg, data);
                });
                socket.onClose(() => {
                    this.closeHost(id);
                });
                socket.onError(() => {
                    this.closeHost(id);
                });
                func(id, app);
            } else {
                socket.close();
                func(0, null);
            }
        };

        this.m_pendingBinds.add(finishBind);
        const timer = setTimeout(finishBind, 1000);
        socket.onError(finishBind);
        socket.onClose(finishBind);
        socket.onOpen(() => {
            if (!handshake.start()) {
                finishBind();
            }
        });
        socket.onRecvBinaryMsg((data: Uint8Array) => {
            const parsed = handshake.receive(data);
            if (parsed === null) {
                return;
            }
            app = parsed.app;
            remoteClientId = parsed.clientId;
            finishBind();
        });
        socket.connect(`ws://127.0.0.1:${port}`);
    }

    /** 主动关闭指定宿主通道 */
    closeChannel(clientId: number): void {
        const session = this.m_sessions.get(clientId);
        if (session !== undefined) {
            session.socket.removeAllListeners();
            this.closeHost(clientId);
            session.socket.close();
        }
    }
}
