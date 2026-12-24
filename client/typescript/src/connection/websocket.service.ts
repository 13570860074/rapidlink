import { EngineEvent } from "@/utils/event";

enum EWebsocketServiceEvent {
    /** 连接成功 */
    Open = 1,
    /** 连接关闭 */
    Close,
    /** 发生错误 */
    Error,
    /** 接收到二进制消息 */
    RecvBinaryMsg,
}

function toUint8Array(data: ArrayBuffer | ArrayBufferView): Uint8Array {
    if (data instanceof Uint8Array) {
        return data;
    }
    if (data instanceof ArrayBuffer) {
        return new Uint8Array(data);
    }
    return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
}

/** WebSocket 服务 */
export class WebsocketService {
    constructor() {
        if (typeof WebSocket !== "undefined") {
            WebsocketService.WebSocketCtor = WebSocket;
        }
        WebsocketService.m_nextConnectId++;
        this.m_id = WebsocketService.m_nextConnectId;
    }

    private static m_nextConnectId: number = 0;
    public static WebSocketCtor: any = null;

    private m_id: number = 0;
    private m_socket: any = null;
    private m_event: EngineEvent = new EngineEvent();
    private m_closeEmitted: boolean = false;

    /** 获得连接 Id */
    id(): number {
        return this.m_id;
    }

    /** 发送数据 */
    send(data: string | Uint8Array): void {
        if (!this.m_socket || this.m_socket.readyState !== 1) {
            throw new Error("WebSocket is not open");
        }
        this.m_socket.send(data);
    }

    /** 连接服务器 */
    connect(url: string): void {
        let WS = WebsocketService.WebSocketCtor;
        if (!WS && typeof globalThis !== "undefined" && (globalThis as any).WebSocket) {
            WS = (globalThis as any).WebSocket;
        }

        if (!WS) {
            this.m_event.emit(EWebsocketServiceEvent.Error, new Error("WebSocket constructor not found"));
            return;
        }

        try {
            const socket = new WS(url);
            this.m_socket = socket;
            this.m_closeEmitted = false;
            socket.binaryType = "arraybuffer";

            socket.onopen = () => {
                this.m_event.emit(EWebsocketServiceEvent.Open);
            };
            socket.onmessage = (event: any) => {
                const data = event.data;
                if (data instanceof ArrayBuffer) {
                    this.m_event.emit(EWebsocketServiceEvent.RecvBinaryMsg, toUint8Array(data));
                } else if (typeof Blob !== "undefined" && data instanceof Blob) {
                    const reader = new FileReader();
                    reader.onload = () => {
                        if (reader.result instanceof ArrayBuffer) {
                            this.m_event.emit(EWebsocketServiceEvent.RecvBinaryMsg, new Uint8Array(reader.result));
                        }
                    };
                    reader.readAsArrayBuffer(data);
                } else if (data && data.buffer instanceof ArrayBuffer && typeof data.byteLength === "number") {
                    this.m_event.emit(EWebsocketServiceEvent.RecvBinaryMsg, toUint8Array(data));
                }
            };
            socket.onclose = () => {
                if (this.m_socket === socket) {
                    this.m_socket = null;
                }

                if (this.m_closeEmitted == false) {
                    this.m_closeEmitted = true;
                    this.m_event.emit(EWebsocketServiceEvent.Close);
                }
            };
            socket.onerror = (err: any) => {
                err?.stopPropagation?.();
                err?.preventDefault?.();
                this.m_event.emit(EWebsocketServiceEvent.Error, err);
            };
        } catch (e) {
            this.m_event.emit(EWebsocketServiceEvent.Error, e);
        }
    }

    /** 关闭连接 */
    close(): void {
        if (this.m_socket) {
            this.m_socket.close();
        }
    }

    /** 接收到二进制数据 */
    onRecvBinaryMsg(func: (data: Uint8Array) => void): number {
        return this.m_event.on(EWebsocketServiceEvent.RecvBinaryMsg, func);
    }

    /** 移除所有监听 */
    removeAllListeners(): void {
        this.m_event.removeAllListeners();
    }

    /** 打开连接回调 */
    onOpen(func: () => void): number {
        return this.m_event.on(EWebsocketServiceEvent.Open, func);
    }

    /** 关闭连接回调 */
    onClose(func: () => void): number {
        return this.m_event.on(EWebsocketServiceEvent.Close, func);
    }

    /** 错误回调 */
    onError(func: (error: any) => void): number {
        return this.m_event.on(EWebsocketServiceEvent.Error, func);
    }
}
