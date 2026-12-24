import { existsSync } from "node:fs";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import type { INativeConnectionBinding } from "./types/native";

/** 与 runtime/script/CMakeLists.txt 中的 OPENCAX_NODE_NATIVE_VERSION 保持一致 */
const NATIVE_VERSION = "v1.0.0";

let g_addon: { connection?: INativeConnectionBinding } | undefined;

/** 映射 Node.js 平台标识到预构建产物命名标签 */
function platformTag(): string {
    if (process.platform === "win32") return "win";
    if (process.platform === "darwin") return "macos";
    return "linux";
}

/** 映射 Node.js 架构标识到预构建产物命名标签 */
function archTag(): string {
    if (process.arch === "ia32") return "x86";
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

/** 从缓存的原生扩展加载 connection 绑定对象 */
export function loadNativeConnectionBinding(): INativeConnectionBinding {
    const connection = loadNativeAddon().connection;
    if (connection === undefined) {
        throw new Error("[@opencax/runtime-script] Invalid native module: connection export is missing.");
    }
    return connection;
}

/** 按当前平台与架构加载并缓存 node_native 原生扩展模块 */
function loadNativeAddon(): { connection?: INativeConnectionBinding } {
    if (g_addon !== undefined) return g_addon;

    const fileName = `node_native_${platformTag()}_${archTag()}_${NATIVE_VERSION}.node`;
    const addonUrl = resolvePrebuildUrl(fileName);
    if (addonUrl === null) {
        const expected = new URL(`../prebuilds/${fileName}`, import.meta.url);
        throw new Error(
            `[@opencax/runtime-script] Native module not found: ${fileURLToPath(expected)}. ` +
            "Build the node_native target for this platform before using native connections.",
        );
    }

    const require = createRequire(import.meta.url);
    g_addon = require(fileURLToPath(addonUrl)) as { connection?: INativeConnectionBinding };
    return g_addon;
}
