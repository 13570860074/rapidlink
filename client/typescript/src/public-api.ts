/** Node 和浏览器入口共用的客户端 API。 */
export { RuntimeClient, runtimeClient } from "./runtime-client";
export { RuntimeAdapter, type RuntimeAdapterInstance } from "./runtime-adapter";
export type { IConnectChannelOptions, IRunHostApp, IRunHostAppsOptions } from "./types/host";
export { RuntimeEnvelopeCtrl, RuntimeMessageType, RuntimeStreamType } from "./types/message";
export type {
    IRuntimeEnvelope,
    IRuntimeTaskOptions, IRuntimeAsyncTaskOptions, IRuntimeStreamOptions,
    IRuntimeSubscriptionOptions, IRuntimeEventOptions, IRuntimeReplyOptions, IRuntimeCancelOptions,
    RuntimeAsyncCallback, RuntimeEventHandler,
} from "./types/message";
