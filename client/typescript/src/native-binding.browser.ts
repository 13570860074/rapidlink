import type { INativeConnectionBinding } from "./types/native";

/** 浏览器入口无原生模块绑定（零 node:* 依赖，打包器直接消除原生分支） */
export function loadNativeConnectionBinding(): INativeConnectionBinding {
    throw new Error("Native module not found: node_client_browser is unavailable in browser environments.");
}
