/** RapidLink Host Node.js / Electron 宿主端公开导出入口 */
export { loadNativeRuntimeBinding } from "./native-binding";
export { RuntimeHost, runtimeHost, runtime } from "./runtime";
export {
    RuntimeDispatchMode,
    RuntimeEnvelopeCtrl,
    RuntimeMessageType,
    RuntimeStreamType,
} from "./types";
export type {
    INativeRuntimeBinding,
    IRuntimeCallbacks,
    IRuntimeCancelOptions,
    IRuntimeEnvelope,
    IRuntimeEventItem,
    IRuntimeEventOptions,
    IRuntimeHostInfo,
    IRuntimeInitOptions,
    IRuntimeReplyOptions,
    IRuntimeStreamOptions,
    IRuntimeTaskOptions,
    RuntimeAsyncCallback,
} from "./types";
