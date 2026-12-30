import { encodeBase64Bytes } from "@/utils/base64";
import type { IClientHandshakeIdentity } from "@/types/host";

/** 控制帧使用的 JSON 协议标识、版本及元数据上限。 */
export const CONTROL_PROTOCOL_NAME = "rapidlink";
export const CONTROL_WIRE_VERSION = 1;
export const MAX_CONTROL_METADATA_BYTES = 256 * 1024;

const g_textEncoder = new TextEncoder();
const g_textDecoder = new TextDecoder("utf-8", { fatal: true });

export abstract class Task {
    abstract flag(): number;

    /** 将对象序列化为标准 UTF-8 JSON 字节流 */
    static encodeJson(value: Record<string, unknown> = {}): Uint8Array {
        return g_textEncoder.encode(JSON.stringify(value));
    }

    /** 解析标准 UTF-8 JSON 对象载荷。 */
    static parseJsonObject(data?: Uint8Array | null): Record<string, unknown> | null {
        if (!data || data.byteLength === 0) {
            return null;
        }
        try {
            const text = g_textDecoder.decode(data);
            const parsed = JSON.parse(text);
            if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) {
                return null;
            }
            return parsed as Record<string, unknown>;
        } catch {
            return null;
        }
    }

    /** 构造最小标准 JSON 空对象 "{}" 字节流 */
    static encodeEmptyObject(): Uint8Array {
        return g_textEncoder.encode("{}");
    }

    /** 编码客户端握手标准 JSON 载荷（可选附带 processId / metadata） */
    static encodeHandshakePayload(identity?: IClientHandshakeIdentity): Uint8Array {
        const body: Record<string, unknown> = {
            protocol: CONTROL_PROTOCOL_NAME,
            version: CONTROL_WIRE_VERSION,
            syncFlag: true,
        };
        if (identity !== undefined) {
            if (typeof identity.processId === "number" && identity.processId > 0) {
                body.processId = identity.processId >>> 0;
            }
            if (identity.metadata !== undefined && identity.metadata.byteLength > 0 && identity.metadata.byteLength <= MAX_CONTROL_METADATA_BYTES) {
                body.metadata = encodeBase64Bytes(identity.metadata);
                body.metadataEncoding = "base64";
            }
        }
        return Task.encodeJson(body);
    }

    /** 校验客户端握手的协议标识和控制协议版本。 */
    static validateHandshakePayload(data?: Uint8Array | null): boolean {
        const obj = Task.parseJsonObject(data);
        return obj?.protocol === CONTROL_PROTOCOL_NAME && obj.version === CONTROL_WIRE_VERSION;
    }
}
