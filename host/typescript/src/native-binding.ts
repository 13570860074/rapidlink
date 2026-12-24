import { existsSync } from "node:fs";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import type { INativeRuntimeBinding } from "./types";

/** 与 runtime/host/CMakeLists.txt 中的 OPENCAX_RUNTIME_VERSION 保持一致 */
const RUNTIME_VERSION = "v1.0.0";

let g_addon: { runtime?: INativeRuntimeBinding } | undefined;

/** 映射 Node.js 平台标识到预构建产物命名标签 */
function platformTag(): string {
    if (process.platform === "win32") {
        return "win";
    }
    if (process.platform === "darwin") {
        return "macos";
    }
    return "linux";
}

/** 映射 Node.js 架构标识到预构建产物命名标签 */
function archTag(): string {
    if (process.arch === "ia32") {
        return "x86";
    }
    return process.arch;
}

/** 加载缓存的 runtime_node 原生绑定对象 */
export function loadNativeRuntimeBinding(): INativeRuntimeBinding {
    const runtime = loadNativeAddon().runtime;
    if (runtime === undefined) {
        throw new Error("[@opencax/runtime-host] Invalid native module: runtime export is missing.");
    }
    return runtime;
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
function loadNativeAddon(): { runtime?: INativeRuntimeBinding } {
    if (g_addon !== undefined) {
        return g_addon;
    }

    const fileName = `runtime_node_${platformTag()}_${archTag()}_${RUNTIME_VERSION}.node`;
    const addonUrl = resolvePrebuildUrl(fileName);
    if (addonUrl === null) {
        const expected = new URL(`../prebuilds/${fileName}`, import.meta.url);
        throw new Error(
            `[@opencax/runtime-host] Native module not found: ${fileURLToPath(expected)}. ` +
            "Build the runtime_node target for this platform before using @opencax/runtime-host.",
        );
    }

    const require = createRequire(import.meta.url);
    g_addon = require(fileURLToPath(addonUrl)) as { runtime?: INativeRuntimeBinding };
    return g_addon;
}
