import { encodeEnvelope, EnvelopeType } from "@rapidlink/envelope";
import type { IClientHandshakeIdentity } from "@/types/host";
import { Task } from "../task";

/** 客户端初始化握手任务（0xFFFF0002）：发送标准 UTF-8 JSON 握手包（可选附带身份元数据） */
export class InitClientTask extends Task {
    static readonly kFlag = 0xffff0002;

    flag(): number {
        return InitClientTask.kFlag;
    }

    static buildEnvelope(version: number, identity?: IClientHandshakeIdentity): Uint8Array | null {
        return encodeEnvelope({
            version,
            id: 0,
            type: EnvelopeType.Request,
            flag: InitClientTask.kFlag,
            payload: Task.encodeHandshakePayload(identity),
        });
    }
}
