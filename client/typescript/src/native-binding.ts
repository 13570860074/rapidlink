import { statSync } from "node:fs";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import { envelopeProtoVersion } from "@rapidlink/envelope";
import type { INativeConnectionBinding } from "./types/native";

/** 与 client/CMakeLists.txt 中的 RAPIDLINK_NODE_NATIVE_VERSION 保持一致 */
const NATIVE_VERSION = "v1.0.0";

/** 两端的原生绑定共用同一代 SDK ABI，独立于 npm 包版本。 */
const CLIENT_ABI_VERSION = 1;
let g_connection: INativeConnectionBinding | undefined;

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

const addonUrl = new URL(`../prebuilds/node_client_${platformTag()}_${archTag()}_${NATIVE_VERSION}.node`, import.meta.url);

/** 只有当前平台缺少预构建文件时才回退，加载或版本错误必须报告给调用者。 */
export function tryLoadNativeConnectionBinding(): INativeConnectionBinding | null {
    if (g_connection) {
        return g_connection;
    }
    if (!statSync(addonUrl, { throwIfNoEntry: false })) {
        return null;
    }

    const require = createRequire(import.meta.url);
    const { connection } = require(fileURLToPath(addonUrl)) as { connection?: INativeConnectionBinding };
    if (typeof connection?.abiVersion !== "function" || typeof connection.envelopeVersion !== "function") {
        throw new Error("[@rapidlink/client] Missing native version exports. Rebuild node_native.");
    }
    const abi = connection.abiVersion();
    const protocol = connection.envelopeVersion();
    if (abi !== CLIENT_ABI_VERSION || protocol !== envelopeProtoVersion()) {
        throw new Error(
            `[@rapidlink/client] Incompatible node_native: ABI ${abi}, Envelope ${protocol}. ` +
            `Expected ABI ${CLIENT_ABI_VERSION}, Envelope ${envelopeProtoVersion()}. Rebuild node_native.`,
        );
    }
    // 随包提供的原生扩展须实现全部方法。自定义传输仍可按能力实现同步收发。
    for (const name of [
        "init", "destroy", "bindChannel", "closeChannel", "sendMsg", "sendSync", "sendSyncInto",
        "registerSyncBuffers", "sendSyncFast", "takeSyncOverflow", "onMsg", "onClose",
        "onFastChannelState", "runHostAppsString",
    ] as const) {
        if (typeof connection[name] !== "function") {
            throw new Error(`[@rapidlink/client] Invalid native module: connection.${name} is missing.`);
        }
    }
    g_connection = connection;
    return connection;
}

/** 显式请求原生绑定时，缺少文件也视为错误。 */
export function loadNativeConnectionBinding(): INativeConnectionBinding {
    const binding = tryLoadNativeConnectionBinding();
    if (!binding) {
        throw new Error(
            `[@rapidlink/client] Native module not found: ${fileURLToPath(addonUrl)}. ` +
            "Build the node_native target for this platform before using native connections.",
        );
    }
    return binding;
}
