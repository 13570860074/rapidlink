/** 运行中的宿主应用信息 */
export interface IRunHostApp {
    hostPort: number;
    hostType: string;
    processId?: number;
    envelopeProtoVersion?: number;
    /** 宿主所属多租户隔离域（默认 "default"） */
    domain?: string;
    /** 宿主自定义元数据字节数组 */
    hostData?: Uint8Array;
}

/** 查询在线宿主列表的可选过滤项 */
export interface IRunHostAppsOptions {
    /**
     * 目标多租户隔离域名称（默认 "default"）。
     */
    domain?: string;
    /**
     * 浏览器或无原生绑定环境下是否通过本机宿主同端口 HTTP 发现接口探测桌面原生宿主。
     * - 当前隔离域未注册本地 WASM 宿主时默认 true；
     * - 已注册本地 WASM 宿主时默认 false，可显式传 true 合并本机桌面宿主。
     */
    scanRemotePorts?: boolean;
    /**
     * 浏览器访问本机宿主 HTTP 发现接口的超时时间（毫秒，默认 350ms）。
     */
    httpTimeoutMs?: number;
}

/** 通信协议版本 */
export const protocolVersion: string = "v1.0.0";

/** 版本字符串转数字 */
export function versionToNumberConversion(version: string): number {
    const filters = version.split(".").filter(Boolean);
    const values: Array<number> = [];
    for (let i = 0; i < filters.length; i++) {
        const digits = filters[i].replace(/\D/g, "");
        values.push(digits ? parseInt(digits, 10) : 0);
    }
    const [major = 0, minor = 0, patch = 0] = values;
    return major * 10000 + minor * 100 + patch;
}
