import { existsSync } from "node:fs";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import type { INativeRuntimeBinding } from "./types.js";

/** 与 host/CMakeLists.txt 中的 RAPIDLINK_RUNTIME_VERSION 保持一致 */
const RUNTIME_VERSION = "v1.0.0";

const ABI_VERSION = 1;
const ENVELOPE_VERSION = 1;
let g_binding: INativeRuntimeBinding | undefined;

/** 映射 Node.js 平台标识到预构建产物命名标签 */
function platformTag(): string {
    if (process.platform === "win32") {
        return "win";
    }
    if (process.platform === "darwin") {
        return "macos";
    }
    return process.platform;
}

/** 映射 Node.js 架构标识到预构建产物命名标签 */
function archTag(): string {
    if (process.arch === "ia32") {
        return "x86";
    }
    return process.arch;
}

/** 在源码目录或打包产物相邻的 prebuilds 目录中定位 .node 预构建文件 */
function resolvePrebuildUrl(fileName: string): URL | null {
    const candidates = [
        new URL(`../prebuilds/${fileName}`, import.meta.url),
        new URL(`../../prebuilds/${fileName}`, import.meta.url),
    ];
    for (const candidate of candidates) {
        if (existsSync(candidate)) {
            return candidate;
        }
    }
    return null;
}

/** 按当前平台与架构加载并缓存原生 .node 扩展模块 */
export function loadNativeRuntimeBinding(): INativeRuntimeBinding {
    if (g_binding !== undefined) {
        return g_binding;
    }

    const fileName = `node_host_${platformTag()}_${archTag()}_${RUNTIME_VERSION}.node`;
    const addonUrl = resolvePrebuildUrl(fileName);
    if (addonUrl === null) {
        const expected = new URL(`../prebuilds/${fileName}`, import.meta.url);
        throw new Error(
            `[@rapidlink/host] Native module not found: ${fileURLToPath(expected)}. ` +
            "Build the runtime_node target for this platform before using @rapidlink/host.",
        );
    }

    const require = createRequire(import.meta.url);
    const { runtime } = require(fileURLToPath(addonUrl)) as { runtime?: INativeRuntimeBinding };
    if (typeof runtime?.abiVersion !== "function" || typeof runtime.envelopeVersion !== "function") {
        throw new Error(`[@rapidlink/host] Missing runtime version exports in ${fileName}.`);
    }
    const abi = runtime.abiVersion();
    const envelope = runtime.envelopeVersion();
    if (abi !== ABI_VERSION || envelope !== ENVELOPE_VERSION) {
        throw new Error(
            `[@rapidlink/host] Incompatible ${fileName}: expected ABI ${ABI_VERSION}, Envelope ${ENVELOPE_VERSION}, ` +
            `got ABI ${abi}, Envelope ${envelope}. Rebuild the runtime_node target.`,
        );
    }
    for (const name of [
        "init", "destroy", "isFastChannel", "isInSyncWait", "hostInfo", "listHosts", "clientInfo", "listClients",
        "closeClient", "task", "taskAsync", "taskSync", "stream", "streamAsync", "streamSync", "reply", "replyError",
        "cancel", "eventCount", "eventEnvelopes", "event", "eventAsync", "eventSync", "onOpen", "onClose",
        "onTask", "onStream", "onEvent", "onCancel", "onReply",
    ] as const) {
        if (typeof runtime[name] !== "function") {
            throw new Error("[@rapidlink/host] Invalid native module: runtime." + name + " is missing.");
        }
    }
    g_binding = runtime;
    return runtime;
}
