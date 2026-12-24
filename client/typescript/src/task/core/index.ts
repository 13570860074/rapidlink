export { InitHostTask, encodeHostWireInfo, parseHostWireInfo } from "./init-host.task";
export type { IHostWireInfo } from "./init-host.task";
export { InitClientTask } from "./init-client.task";
export { QueryHostInfoTask } from "./query-host-info.task";
export { CreateFastChannelTask } from "./create-fast-channel.task";
export type { IFastChannelReply } from "./create-fast-channel.task";
export { CloseFastChannelTask } from "./close-fast-channel.task";

import { InitHostTask } from "./init-host.task";
import { InitClientTask } from "./init-client.task";
import { QueryHostInfoTask } from "./query-host-info.task";
import { CreateFastChannelTask } from "./create-fast-channel.task";
import { CloseFastChannelTask } from "./close-fast-channel.task";

export const CONTROL_FLAGS = {
    InitHost: InitHostTask.kFlag,
    InitClient: InitClientTask.kFlag,
    QueryHostInfo: QueryHostInfoTask.kFlag,
    CreateFastChannel: CreateFastChannelTask.kFlag,
    CloseFastChannel: CloseFastChannelTask.kFlag,
} as const;
