import type { IRunHostApp } from "@/types/host";

const g_textEncoder = new TextEncoder();

/** 宿主默认监听端口区间起始端口（每条 WebSocket 均在同端口提供对应 HTTP 服务） */
export const HOST_PORT_START = 12500;

/** 宿主默认监听端口区间结束端口（含，共 30 个端口 12500..12529） */
export const HOST_PORT_END = 12529;

/** 宿主默认监听端口总数 */
export const HOST_PORT_COUNT = HOST_PORT_END - HOST_PORT_START + 1;

/** 跨环境（Browser / Worker / Node）纯 JS Base64 解码为 Uint8Array */
export function decodeBase64Bytes(b64: string): Uint8Array {
    if (!b64) {
        return new Uint8Array(0);
    }
    if (typeof atob === "function") {
        const bin = atob(b64);
        const out = new Uint8Array(bin.length);
        for (let i = 0; i < bin.length; i++) {
            out[i] = bin.charCodeAt(i) & 0xff;
        }
        return out;
    }
    const clean = b64.replace(/[\r\n\s]/g, "");
    const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const bytes: number[] = [];
    let buffer = 0;
    let bits = 0;
    for (let i = 0; i < clean.length; i++) {
        const ch = clean[i];
        if (ch === "=") break;
        const val = alphabet.indexOf(ch);
        if (val < 0) continue;
        buffer = (buffer << 6) | val;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            bytes.push((buffer >> bits) & 0xff);
        }
    }
    return new Uint8Array(bytes);
}

/** 将字符串或 Uint8Array 归一化为独立 Uint8Array */
export function coerceHostDataBytes(data?: Uint8Array | string | null): Uint8Array {
    if (data === null || data === undefined) {
        return new Uint8Array(0);
    }
    if (typeof data === "string") {
        return g_textEncoder.encode(data);
    }
    return new Uint8Array(data);
}

/** 将本地宿主表或宿主同端口 HTTP 发现接口返回的 JSON 宿主条目解码为统一 IRunHostApp */
export function decodeJsonHostRecord(raw: unknown): IRunHostApp | null {
    if (!raw || typeof raw !== "object") {
        return null;
    }
    const obj = raw as Record<string, unknown>;
    const hostPort = typeof obj.hostPort === "number" ? (obj.hostPort | 0) : 0;
    if (hostPort <= 0) {
        return null;
    }
    const hostType = typeof obj.hostType === "string" ? obj.hostType : "";
    const processId = typeof obj.processId === "number" ? (obj.processId >>> 0) : undefined;
    const envelopeProtoVersion =
        typeof obj.envelopeProtoVersion === "number" ? (obj.envelopeProtoVersion >>> 0) : 1;

    let hostData = new Uint8Array(0);
    if (obj.hostData instanceof Uint8Array) {
        hostData = new Uint8Array(obj.hostData);
    } else if (typeof obj.hostData === "string" && obj.hostData.length > 0) {
        hostData = obj.hostDataEncoding === "base64"
            ? decodeBase64Bytes(obj.hostData)
            : g_textEncoder.encode(obj.hostData);
    }

    return {
        hostPort,
        hostType,
        processId,
        envelopeProtoVersion,
        hostData,
    };
}

/**
 * 解析宿主表 JSON 文本（兼容 `hosts` 与 `apps` 字段）。
 * requireMagic=true 时（如浏览器请求本机宿主同端口 HTTP 接口），强制校验 `"magic": "RAPIDLINK_V1"` 以排除第三方服务占用端口。
 */
export function parseHostsDiscoveryJson(
    jsonText: string,
    requireMagic: boolean = false,
): Array<IRunHostApp> | null {
    try {
        const parsed = JSON.parse(jsonText) as Record<string, unknown>;
        if (!parsed || typeof parsed !== "object") {
            return null;
        }
        if (requireMagic && parsed.magic !== "RAPIDLINK_V1") {
            return null;
        }
        const list = Array.isArray(parsed.hosts)
            ? parsed.hosts
            : (Array.isArray(parsed.apps) ? parsed.apps : null);
        if (list === null) {
            return requireMagic ? null : [];
        }
        const out: Array<IRunHostApp> = [];
        for (const item of list) {
            const app = decodeJsonHostRecord(item);
            if (app !== null) {
                out.push(app);
            }
        }
        return out;
    } catch {
        return null;
    }
}
