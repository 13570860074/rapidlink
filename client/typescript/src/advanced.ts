// 直接导入高级入口时也要安装原生加载器，浏览器入口保持纯 JS。
import { installNativeLoader } from "./node-init";

installNativeLoader();
export { loadNativeConnectionBinding } from "./native-binding";
export * from "./advanced-api";
