/** 供自定义传输、协议适配和诊断使用的底层接口。 */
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
