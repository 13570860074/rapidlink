/** Node 和浏览器入口共用的客户端 API。 */
export { RuntimeClient, runtimeClient } from "./runtime-client";
export { Application as RuntimeClientApplication } from "./application/application";
export { HOST_PORT_COUNT, HOST_PORT_END, HOST_PORT_START } from "./connection/host-discovery";
export { MAX_CONTROL_METADATA_BYTES } from "./task/task";
export { WASM_SAB_PROTOCOL, supportsAtomicsSyncWait } from "./connection/wasm/wasm-sab.protocol";
export { WasmSabHub, type IWasmSabHubOptions } from "./connection/wasm/wasm-sab.hub";
export { WasmSabChannel } from "./connection/wasm/wasm-sab.channel";
export { registerLocalHost, unregisterLocalHost, listLocalHosts, updateLocalHostMeta } from "./connection/wasm/wasm-host.registry";
export type { ILocalHostChannel, ILocalHostMetaUpdate, ILocalHostOptions, IRegisteredLocalHost } from "./connection/wasm/wasm-host.registry";
export type { IConnectChannelOptions, IRunHostApp, IRunHostAppsOptions } from "./types/host";
export { RuntimeEnvelopeCtrl, RuntimeMessageType, RuntimeStreamType } from "./types/message";
export type {
    IRuntimeEnvelope, IRuntimeSendOptions, IRuntimeWaitOptions,
    IRuntimeTaskOptions, IRuntimeAsyncTaskOptions, IRuntimeStreamOptions,
    IRuntimeSubscriptionOptions, IRuntimeEventOptions, IRuntimeReplyOptions, IRuntimeCancelOptions,
    RuntimeAsyncCallback,
} from "./types/message";
