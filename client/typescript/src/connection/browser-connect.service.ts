import { envelopeProtoVersion } from "@rapidlink/envelope";
import { IRunHostApp } from "@/types/host";
import { EngineEvent } from "@/utils/event";
import { buildInitScriptPacket, ConnectService, parseInitHostEnvelope } from "./connect.service";
import { WebsocketService } from "./websocket.service";

enum EHostEvent {
    kClose,
    kMsg,
}

export class BrowserConnectService extends ConnectService {

    private m_connectServices: Map<number, WebsocketService> = new Map();
    private m_hostEventMap: Map<number, EngineEvent> = new Map();

    private closeHost(clientId: number): void {
        this.m_connectServices.delete(clientId);
        const event = this.m_hostEventMap.get(clientId);
        if (event === undefined) {
            return;
        }
        event.emit(EHostEvent.kClose);
        this.m_hostEventMap.delete(clientId);
    }

    async init(): Promise<boolean> {
        return true;
    }

    /** 销毁 */
    destroy(): void {
        this.cancelPendingBinds();
        for (const service of this.m_connectServices.values()) {
            service.removeAllListeners();
            service.close();
        }
        this.m_connectServices.clear();
        this.m_hostEventMap.clear();
    }

    /** 向宿主发送消息 */
    sendMsg(clientId: number, data: Uint8Array): boolean {
        const service = this.m_connectServices.get(clientId);
        if (service !== undefined) {
            try {
                service.send(data);
                return true;
            } catch {
                return false;
            }
        }
        return false;
    }

    /** 浏览器纯 WebSocket 后端不支持同步阻塞等待 */
    sendSync(_clientId: number, _data: Uint8Array): Uint8Array | null {
        return null;
    }

    /** 浏览器纯 WebSocket 后端无共享内存加速通道 */
    isFastChannel(_clientId: number): boolean {
        return false;
    }

    /** 监听到宿主消息 */
    onMsg(clientId: number, func: (data: Uint8Array) => void): void {
        this.m_hostEventMap.get(clientId)?.on(EHostEvent.kMsg, func);
    }

    /** 监听到宿主关闭事件 */
    onClose(clientId: number, func: () => void): void {
        this.m_hostEventMap.get(clientId)?.on(EHostEvent.kClose, func);
    }

    /** 绑定宿主通道；纯 JS 后端的探测与正式连接均只使用 WebSocket */
    bindChannel(port: number, func: (clientId: number, app: IRunHostApp) => void, _probe: boolean = false): void {
        let app: IRunHostApp = null;
        const socket = new WebsocketService();

        const funcComplete = () => {
            if (!this.m_pendingBinds.delete(funcComplete)) {
                return;
            }
            clearTimeout(timer);
            socket.removeAllListeners();

            if (app !== null) {
                const id = socket.id();
                const event = new EngineEvent();
                this.m_connectServices.set(id, socket);
                this.m_hostEventMap.set(id, event);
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

        this.m_pendingBinds.add(funcComplete);
        const timer = setTimeout(funcComplete, 1000);
        socket.onError(funcComplete);
        socket.onClose(funcComplete);
        socket.onOpen(() => {
            const envelopeByte = buildInitScriptPacket(envelopeProtoVersion());
            if (envelopeByte !== null) {
                socket.send(envelopeByte);
            }
        });
        socket.onRecvBinaryMsg((data: Uint8Array) => {
            const parsed = parseInitHostEnvelope(data);
            if (parsed === null) {
                return;
            }
            if (parsed.version < envelopeProtoVersion()) {
                const envelopeByte = buildInitScriptPacket(parsed.version);
                if (envelopeByte !== null) {
                    socket.send(envelopeByte);
                }
            }
            app = parsed.app;
            funcComplete();
        });
        socket.connect(`ws://127.0.0.1:${port}`);
    }

    /** 关闭宿主通道 */
    closeChannel(clientId: number): void {
        const socket = this.m_connectServices.get(clientId);
        if (socket !== undefined) {
            socket.removeAllListeners();
            this.closeHost(clientId);
            socket.close();
        }
    }
}
