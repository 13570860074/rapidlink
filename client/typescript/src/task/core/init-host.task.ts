import { decodeEnvelope } from "@rapidlink/envelope";
import type { IConnectedHostApp } from "@/types/host";
import { decodeBase64Bytes, encodeBase64Bytes } from "@/utils/base64";
import { MAX_CONTROL_METADATA_BYTES, Task } from "../task";

/** 宿主初始化消息中的身份和能力字段，解析后再分别交给连接层与业务层。 */
export interface IHostWireInfo {
    /** 宿主监听端口或本地 WASM 虚拟端口。 */
    hostPort: number;
    /** 宿主进程或实例标识。 */
    processId: number;
    /** 宿主声明的 Envelope 版本，用于后续业务帧编解码。 */
    envelopeProtoVersion?: number;
    /** 宿主分配的客户端编号，浏览器 HTTP 轮询用它关联原 WebSocket 连接。 */
    clientId?: number;
    /** 宿主是否识别带同步标记的请求，这一能力不会传入业务回调。 */
    syncFlag?: boolean;
    /** 业务定义的宿主类型，同类型可以有多个实例。 */
    hostType: string;
    /** 解码后的宿主元数据，文本和二进制输入统一转换成字节。 */
    metadata: Uint8Array;
}

const g_textEncoder = new TextEncoder();
const g_strictUtf8Decoder = new TextDecoder("utf-8", { fatal: true });

/** 判断元数据能否直接写为 JSON 字符串，含控制字节或非法 UTF-8 时使用 Base64。 */
function tryDecodePrintableUtf8(bytes: Uint8Array): string | null {
    for (let i = 0; i < bytes.byteLength; i++) {
        const c = bytes[i];
        if (c === 0 || (c < 0x20 && c !== 0x09 && c !== 0x0a && c !== 0x0d)) {
            return null;
        }
    }
    try {
        return g_strictUtf8Decoder.decode(bytes);
    } catch {
        return null;
    }
}

/** 宿主初始化握手任务（0xFFFF0001）：载荷为标准 UTF-8 JSON 对象，与本地宿主表 JSON 结构严格统一 */
export class InitHostTask extends Task {
    static readonly kFlag = 0xffff0001;

    flag(): number {
        return InitHostTask.kFlag;
    }

    static encode(info: IHostWireInfo): Uint8Array | null {
        const metadata = info.metadata ?? new Uint8Array(0);
        if (metadata.byteLength > MAX_CONTROL_METADATA_BYTES) {
            return null;
        }
        const doc: Record<string, unknown> = {
            hostPort: info.hostPort | 0,
            processId: info.processId >>> 0,
            envelopeProtoVersion: (info.envelopeProtoVersion ?? 1) >>> 0,
            hostType: info.hostType ?? "",
        };
        if (info.syncFlag === true) doc.syncFlag = true;
        if (typeof info.clientId === "number" && info.clientId > 0) {
            doc.clientId = info.clientId >>> 0;
        }
        if (metadata.byteLength > 0) {
            const utf8Text = tryDecodePrintableUtf8(metadata);
            if (utf8Text !== null) {
                doc.metadata = utf8Text;
                doc.metadataEncoding = "utf8";
            } else {
                doc.metadata = encodeBase64Bytes(metadata);
                doc.metadataEncoding = "base64";
            }
        }
        return Task.encodeJson(doc);
    }

    static decode(data?: Uint8Array | null): IHostWireInfo | null {
        const obj = Task.parseJsonObject(data);
        if (obj === null || typeof obj.hostPort !== "number" || !Number.isFinite(obj.hostPort)) {
            return null;
        }
        const hostPort = obj.hostPort | 0;
        const processId = typeof obj.processId === "number" ? (obj.processId >>> 0) : 0;
        const envelopeProtoVersion =
            typeof obj.envelopeProtoVersion === "number" ? (obj.envelopeProtoVersion >>> 0) : 1;
        const clientId = typeof obj.clientId === "number" ? (obj.clientId >>> 0) : 0;
        const hostType = typeof obj.hostType === "string" ? obj.hostType : "";

        let metadata = new Uint8Array(0);
        if (typeof obj.metadata === "string" && obj.metadata.length > 0) {
            metadata = obj.metadataEncoding === "base64"
                ? decodeBase64Bytes(obj.metadata)
                : g_textEncoder.encode(obj.metadata);
        }
        if (metadata.byteLength > MAX_CONTROL_METADATA_BYTES) {
            return null;
        }
        return {
            hostPort,
            processId,
            envelopeProtoVersion,
            ...(clientId > 0 ? { clientId } : {}),
            ...(obj.syncFlag === true ? { syncFlag: true } : {}),
            hostType,
            metadata,
        };
    }

    static parseEnvelope(data: Uint8Array): { version: number; clientId: number; app: IConnectedHostApp | null } | null {
        const envelope = decodeEnvelope(data);
        if (envelope === null || envelope.flag !== InitHostTask.kFlag) {
            return null;
        }
        const wire = InitHostTask.decode(envelope.payload);
        if (wire === null) {
            return { version: envelope.version, clientId: 0, app: null };
        }
        return {
            version: envelope.version,
            clientId: wire.clientId ?? 0,
            app: {
                envelopeProtoVersion: envelope.version,
                ...(wire.syncFlag ? { syncFlag: true } : {}),
                hostPort: wire.hostPort,
                hostType: wire.hostType,
                processId: wire.processId,
                metadata: wire.metadata,
            },
        };
    }
}
