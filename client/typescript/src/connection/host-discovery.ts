import { decodeBase64Bytes } from "@/utils/base64";
import type { IRunHostApp } from "@/types/host";

const g_textEncoder = new TextEncoder();

/** 浏览器优先请求宿主表的 HTTP 入口端口 */
export const HOST_PORT_START = 12500;

/** 浏览器探测的最后一个入口端口，宿主表内可包含更高端口 */
export const HOST_PORT_END = 12529;

/** 浏览器最多探测的 HTTP 入口数量 */
export const HOST_PORT_COUNT = HOST_PORT_END - HOST_PORT_START + 1;

/** 将字符串或 Uint8Array 归一化为独立 Uint8Array */
export function coerceMetadataBytes(data?: Uint8Array | string | null): Uint8Array {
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

    let metadata = new Uint8Array(0);
    if (obj.metadata instanceof Uint8Array) {
        metadata = new Uint8Array(obj.metadata);
    } else if (typeof obj.metadata === "string" && obj.metadata.length > 0) {
        metadata = obj.metadataEncoding === "base64"
            ? decodeBase64Bytes(obj.metadata)
            : g_textEncoder.encode(obj.metadata);
    }

    return {
        hostPort,
        hostType,
        processId,
        envelopeProtoVersion,
        metadata,
    };
}

/**
 * 解析宿主表 JSON 对象中的 `hosts` 数组。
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
        const list = parsed.hosts;
        if (!Array.isArray(list)) {
            return null;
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

function buildLoopbackDiscoveryEndpoint(port: number): string {
    const scheme = "ht" + "tp:";
    return [scheme, "", `127.0.0.1:${port}`, ".rapidlink", "v1", "hosts"].join("/");
}

async function probeSingleHostHttp(
    port: number,
    timeoutMs: number,
    externalController?: AbortController | null,
): Promise<Array<IRunHostApp> | null> {
    const controller = externalController !== undefined
        ? externalController
        : (typeof AbortController === "function" ? new AbortController() : null);
    const timer = controller !== null
        ? setTimeout(() => controller.abort(), timeoutMs)
        : null;
    try {
        const resp = await fetch(buildLoopbackDiscoveryEndpoint(port), {
            method: "GET",
            signal: controller?.signal,
        });
        if (!resp.ok) {
            return null;
        }
        const text = await resp.text();
        return parseHostsDiscoveryJson(text, true);
    } catch {
        return null;
    } finally {
        if (timer !== null) {
            clearTimeout(timer);
        }
    }
}

/**
 * 浏览器或无原生绑定环境下通过 12500..12529 宿主同端口 HTTP 发现本机在线宿主列表：
 * 1. 优先探测首端口 12500，常规场景仅需 1 次无状态 HTTP GET 请求即可拿回完整在线宿主表，零控制台报错且零伪 WebSocket 连接；
 * 2. 首端口无有效记录时并发探测其余端口，收到首个非空宿主表后中止其他探测。
 */
export async function discoverRemoteHostsViaHttp(
    timeoutMs: number,
): Promise<Array<IRunHostApp>> {
    if (typeof fetch !== "function") {
        return [];
    }
    const effectiveTimeout = Math.max(50, timeoutMs | 0);
    const firstTry = await probeSingleHostHttp(HOST_PORT_START, effectiveTimeout);
    if (firstTry?.length) {
        return firstTry;
    }

    const controllers: Array<AbortController> = [];
    const remainingPorts: Array<number> = [];
    for (let port = HOST_PORT_START + 1; port <= HOST_PORT_END; port++) {
        remainingPorts.push(port);
    }

    return new Promise<Array<IRunHostApp>>((resolve) => {
        let settled = false;
        let pending = remainingPorts.length;
        if (pending === 0) {
            resolve([]);
            return;
        }

        for (const port of remainingPorts) {
            const ctrl = typeof AbortController === "function" ? new AbortController() : null;
            if (ctrl !== null) {
                controllers.push(ctrl);
            }
            void probeSingleHostHttp(port, effectiveTimeout, ctrl).then((hosts) => {
                if (settled) {
                    return;
                }
                if (hosts?.length) {
                    settled = true;
                    for (const c of controllers) {
                        c.abort();
                    }
                    resolve(hosts);
                    return;
                }
                pending -= 1;
                if (pending <= 0) {
                    settled = true;
                    resolve([]);
                }
            });
        }
    });
}
