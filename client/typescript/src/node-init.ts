/** RapidLink Client Node.js / Electron 入口：默认注入 node_native 原生连接绑定加载器 */
import { NativeConnectService } from "./connection/native/native-connect.service";
import { tryLoadNativeConnectionBinding } from "./native-binding";

export function installNativeLoader(): void {
    NativeConnectService.setDefaultLoader(tryLoadNativeConnectionBinding);
}
