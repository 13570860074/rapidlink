/** RapidLink Client 浏览器端入口：显式禁用原生 node_native 加载器，使用宿主同端口 HTTP 发现 + WebSocket + WASM SAB 传输 */
import { NativeConnectService } from "./connection/native-connect.service";

NativeConnectService.setDefaultLoader(null);

export { loadNativeConnectionBinding } from "./native-binding.browser";
export { ScriptRuntime, scriptRuntime } from "./script-runtime";
export { Application as ScriptRuntimeApplication } from "./application/application";
export { ConnectManager } from "./connection/connect.manager";
export { ConnectService, buildInitScriptPacket, parseInitHostEnvelope } from "./connection/connect.service";
export {
    HOST_PORT_COUNT,
    HOST_PORT_END,
    HOST_PORT_START,
    coerceHostDataBytes,
    decodeBase64Bytes,
    decodeJsonHostRecord,
    normalizeDomain,
    parseHostsDiscoveryJson,
} from "./connection/host-discovery";
export {
    CONTROL_PROTOCOL_NAME,
    CONTROL_WIRE_VERSION,
    MAX_CONTROL_HOST_DATA_BYTES,
    Task,
    encodeControlPing,
    parseControlPing,
} from "./task/task";
export {
    CONTROL_FLAGS,
    CloseFastChannelTask,
    CreateFastChannelTask,
    InitClientTask,
    InitHostTask,
    QueryHostInfoTask,
    encodeHostWireInfo,
    parseHostWireInfo,
} from "./task/core";
export type { IFastChannelReply, IHostWireInfo } from "./task/core";
export { TaskManager } from "./task/task.manager";
export { EventManager, EEventState } from "./event/event.manager";
export { EngineEvent } from "./utils/event";
export { WebsocketService } from "./connection/websocket.service";
export { WASM_SAB_PROTOCOL, WasmSabHub, WasmSabChannel, supportsAtomicsSyncWait } from "./connection/wasm-sab.protocol";
export type { IWasmSabHubOptions } from "./connection/wasm-sab.protocol";
export { registerLocalHost, unregisterLocalHost, listLocalHosts, updateLocalHostMeta } from "./connection/wasm-connect.service";
export type { ILocalHostChannel, ILocalHostMetaUpdate, ILocalHostOptions, IRegisteredLocalHost } from "./connection/wasm-connect.service";
export { protocolVersion, versionToNumberConversion } from "./types/host";
export type { IRunHostApp, IRunHostAppsOptions } from "./types/host";
export type { INativeConnectionBinding, INativeRunHostApp, NativeBindingLoader } from "./types/native";
