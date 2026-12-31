import { EngineEvent } from "@/utils/event";

enum EWebSocketClientEvent {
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

type BrowserSocket = Pick<WebSocket,
    "readyState" | "binaryType" | "send" | "close" | "onopen" | "onmessage" | "onclose" | "onerror"
>;

/** 浏览器 WebSocket 客户端 */
export class WebSocketClient {
    constructor() {
        if (typeof WebSocket !== "undefined") {
            WebSocketClient.WebSocketCtor = WebSocket;
        }
        this.m_id = ++WebSocketClient.m_nextConnectionId;
    }

    private static m_nextConnectionId: number = 0;
    public static WebSocketCtor: (new (url: string) => BrowserSocket) | null = null;

    private readonly m_id: number;
    private m_socket: BrowserSocket | null = null;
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
        const WS = WebSocketClient.WebSocketCtor ?? globalThis.WebSocket;

        if (!WS) {
            this.m_event.emit(EWebSocketClientEvent.Error, new Error("WebSocket constructor not found"));
            return;
        }

        try {
            const socket = new WS(url);
            this.m_socket = socket;
            this.m_closeEmitted = false;
            socket.binaryType = "arraybuffer";

            socket.onopen = () => {
                this.m_event.emit(EWebSocketClientEvent.Open);
            };
            socket.onmessage = (event: MessageEvent<unknown>) => {
                const data = event.data;
                if (data instanceof ArrayBuffer) {
                    this.m_event.emit(EWebSocketClientEvent.RecvBinaryMsg, toUint8Array(data));
                } else if (typeof Blob !== "undefined" && data instanceof Blob) {
                    const reader = new FileReader();
                    reader.onload = () => {
                        if (reader.result instanceof ArrayBuffer) {
                            this.m_event.emit(EWebSocketClientEvent.RecvBinaryMsg, new Uint8Array(reader.result));
                        }
                    };
                    reader.readAsArrayBuffer(data);
                } else if (ArrayBuffer.isView(data) && data.buffer instanceof ArrayBuffer) {
                    this.m_event.emit(EWebSocketClientEvent.RecvBinaryMsg, toUint8Array(data));
                }
            };
            socket.onclose = () => {
                if (this.m_socket === socket) {
                    this.m_socket = null;
                }

                if (this.m_closeEmitted == false) {
                    this.m_closeEmitted = true;
                    this.m_event.emit(EWebSocketClientEvent.Close);
                }
            };
            socket.onerror = (err: Event) => {
                err?.stopPropagation?.();
                err?.preventDefault?.();
                this.m_event.emit(EWebSocketClientEvent.Error, err);
            };
        } catch (e) {
            this.m_event.emit(EWebSocketClientEvent.Error, e);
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
        return this.m_event.on(EWebSocketClientEvent.RecvBinaryMsg, func);
    }

    /** 移除所有监听 */
    removeAllListeners(): void {
        this.m_event.removeAllListeners();
    }

    /** 打开连接回调 */
    onOpen(func: () => void): number {
        return this.m_event.on(EWebSocketClientEvent.Open, func);
    }

    /** 关闭连接回调 */
    onClose(func: () => void): number {
        return this.m_event.on(EWebSocketClientEvent.Close, func);
    }

    /** 错误回调 */
    onError(func: (error: unknown) => void): number {
        return this.m_event.on(EWebSocketClientEvent.Error, func);
    }
}
