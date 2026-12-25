import { decodeEnvelope } from "@rapidlink/envelope";
import type { IRunHostApp } from "@/types/host";
import { decodeBase64Bytes, normalizeDomain } from "@/connection/host-discovery";
import { MAX_CONTROL_HOST_DATA_BYTES, Task } from "../task";

export interface IHostWireInfo {
    hostPort: number;
    processId: number;
    envelopeProtoVersion?: number;
    hostType: string;
    domain: string;
    hostData: Uint8Array;
}

const g_textEncoder = new TextEncoder();
const g_strictUtf8Decoder = new TextDecoder("utf-8", { fatal: true });

function encodeBase64Bytes(bytes: Uint8Array): string {
    if (bytes.byteLength === 0) {
        return "";
    }
    if (typeof btoa === "function") {
        let bin = "";
        for (let i = 0; i < bytes.byteLength; i++) {
            bin += String.fromCharCode(bytes[i]);
        }
        return btoa(bin);
    }
    const table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let out = "";
    for (let i = 0; i < bytes.byteLength; i += 3) {
        const b0 = bytes[i];
        const b1 = i + 1 < bytes.byteLength ? bytes[i + 1] : 0;
        const b2 = i + 2 < bytes.byteLength ? bytes[i + 2] : 0;
        const triple = (b0 << 16) | (b1 << 8) | b2;
        out += table[(triple >> 18) & 0x3f];
        out += table[(triple >> 12) & 0x3f];
        out += i + 1 < bytes.byteLength ? table[(triple >> 6) & 0x3f] : "=";
        out += i + 2 < bytes.byteLength ? table[triple & 0x3f] : "=";
    }
    return out;
}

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
        const hostData = info.hostData ?? new Uint8Array(0);
        if (hostData.byteLength > MAX_CONTROL_HOST_DATA_BYTES) {
            return null;
        }
        const doc: Record<string, unknown> = {
            hostPort: info.hostPort | 0,
            processId: info.processId >>> 0,
            envelopeProtoVersion: (info.envelopeProtoVersion ?? 1) >>> 0,
            hostType: info.hostType ?? "",
            domain: normalizeDomain(info.domain),
        };
        if (hostData.byteLength > 0) {
            const utf8Text = tryDecodePrintableUtf8(hostData);
            if (utf8Text !== null) {
                doc.hostData = utf8Text;
                doc.hostDataEncoding = "utf8";
            } else {
                doc.hostData = encodeBase64Bytes(hostData);
                doc.hostDataEncoding = "base64";
            }
        }
        return Task.encodeJson(doc);
    }

    static decode(data?: Uint8Array | null): IHostWireInfo | null {
        const obj = Task.parseJsonObject(data, false);
        if (obj === null || typeof obj.hostPort !== "number" || !Number.isFinite(obj.hostPort)) {
            return null;
        }
        const hostPort = obj.hostPort | 0;
        const processId = typeof obj.processId === "number" ? (obj.processId >>> 0) : 0;
        const envelopeProtoVersion =
            typeof obj.envelopeProtoVersion === "number" ? (obj.envelopeProtoVersion >>> 0) : 1;
        const hostType = typeof obj.hostType === "string" ? obj.hostType : "";
        const domain = normalizeDomain(typeof obj.domain === "string" ? obj.domain : "default");

        let hostData = new Uint8Array(0);
        if (typeof obj.hostData === "string" && obj.hostData.length > 0) {
            hostData = obj.hostDataEncoding === "base64"
                ? decodeBase64Bytes(obj.hostData)
                : g_textEncoder.encode(obj.hostData);
        }
        if (hostData.byteLength > MAX_CONTROL_HOST_DATA_BYTES) {
            return null;
        }
        return {
            hostPort,
            processId,
            envelopeProtoVersion,
            hostType,
            domain,
            hostData,
        };
    }

    static parseEnvelope(data: Uint8Array): { version: number; app: IRunHostApp | null } | null {
        const envelope = decodeEnvelope(data);
        if (envelope === null || envelope.flag !== InitHostTask.kFlag) {
            return null;
        }
        const wire = InitHostTask.decode(envelope.payload);
        if (wire === null) {
            return { version: envelope.version, app: null };
        }
        return {
            version: envelope.version,
            app: {
                envelopeProtoVersion: envelope.version,
                hostPort: wire.hostPort,
                hostType: wire.hostType,
                processId: wire.processId,
                domain: wire.domain,
                hostData: wire.hostData,
            },
        };
    }
}

export const encodeHostWireInfo = InitHostTask.encode;
export const parseHostWireInfo = InitHostTask.decode;
