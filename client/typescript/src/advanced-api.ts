/** 供自定义传输、协议适配和诊断使用的底层接口。 */
export { ChannelClient } from "./channel-client";
export type { IRuntimeSendOptions, IRuntimeWaitOptions } from "./types/message";
export { Application as RuntimeClientApplication } from "./application/application";
export { HOST_PORT_COUNT, HOST_PORT_END, HOST_PORT_START } from "./connection/host-discovery";
export { MAX_CONTROL_METADATA_BYTES } from "./task/task";
export { WASM_SAB_PROTOCOL, supportsAtomicsSyncWait } from "./connection/wasm/wasm-sab.protocol";
export { WasmSabHub, type IWasmSabHubOptions } from "./connection/wasm/wasm-sab.hub";
export { WasmSabChannel } from "./connection/wasm/wasm-sab.channel";
export { registerLocalHost, unregisterLocalHost, listLocalHosts, updateLocalHostMeta } from "./connection/wasm/wasm-host.registry";
export type { ILocalHostChannel, ILocalHostMetaUpdate, ILocalHostOptions, IRegisteredLocalHost } from "./connection/wasm/wasm-host.registry";
export { ConnectManager } from "./connection/connect.manager";
export { ConnectService } from "./connection/connect.service";
export { buildInitClientEnvelope, parseInitHostEnvelope } from "./connection/handshake";
export {
    coerceMetadataBytes,
    decodeJsonHostRecord,
    parseHostsDiscoveryJson,
} from "./connection/host-discovery";
export {
    CONTROL_PROTOCOL_NAME,
    CONTROL_WIRE_VERSION,
    Task,
} from "./task/task";
export {
    CONTROL_FLAGS,
    CloseFastChannelTask,
    CreateFastChannelTask,
    InitClientTask,
    InitHostTask,
    QueryHostInfoTask,
} from "./task/core";
export type { IFastChannelReply, IHostWireInfo } from "./task/core";
export { TaskManager } from "./task/task.manager";
export { EventManager, EEventState } from "./event/event.manager";
export { EngineEvent } from "./utils/event";
export { decodeBase64Bytes, encodeBase64Bytes } from "./utils/base64";
export { WebSocketClient } from "./connection/browser/websocket.client";
export type { IClientHandshakeIdentity } from "./types/host";
export type { INativeConnectionBinding, INativeRunHostApp, NativeBindingLoader } from "./types/native";
