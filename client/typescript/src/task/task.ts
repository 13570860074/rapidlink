/**
 * 客户端内部控制任务基类（与 C++ `task-manager/task.h` 镜像对称）：
 * 每个核心协议任务独立为一个派生类，位于 `task/core/`，载荷统一采用标准 UTF-8 JSON 对象。
 */
export const CONTROL_PROTOCOL_NAME = "rapidlink";
export const CONTROL_WIRE_VERSION = 1;
export const MAX_CONTROL_HOST_DATA_BYTES = 256 * 1024;

const g_textEncoder = new TextEncoder();
const g_textDecoder = new TextDecoder("utf-8", { fatal: true });

export abstract class Task {
    abstract flag(): number;

    /** 将对象序列化为标准 UTF-8 JSON 字节流 */
    static encodeJson(value: Record<string, unknown> = {}): Uint8Array {
        return g_textEncoder.encode(JSON.stringify(value));
    }

    /** 解析标准 UTF-8 JSON 对象载荷（allowEmpty=true 时允许 0 字节视为空对象） */
    static parseJsonObject(
        data?: Uint8Array | null,
        allowEmpty: boolean = false,
    ): Record<string, unknown> | null {
        if (!data || data.byteLength === 0) {
            return allowEmpty ? {} : null;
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

    /** 编码客户端握手标准 JSON 载荷 {"protocol":"rapidlink","version":1} */
    static encodeHandshakePayload(): Uint8Array {
        return Task.encodeJson({
            protocol: CONTROL_PROTOCOL_NAME,
            version: CONTROL_WIRE_VERSION,
        });
    }

    /** 校验客户端握手或空请求标准 JSON 载荷 */
    static validateHandshakePayload(data?: Uint8Array | null): boolean {
        const obj = Task.parseJsonObject(data, false);
        if (obj === null) {
            return false;
        }
        if (obj.protocol !== undefined && obj.protocol !== CONTROL_PROTOCOL_NAME) {
            return false;
        }
        return true;
    }
}

export const encodeControlPing = Task.encodeHandshakePayload;
export const parseControlPing = Task.validateHandshakePayload;
