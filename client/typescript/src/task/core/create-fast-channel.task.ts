import { encodeEnvelope, EnvelopeCtrl, EnvelopeType } from "@rapidlink/envelope";
import { Task } from "../task";

export interface IFastChannelReply {
    stateCode: number;
    channelName: string;
}

/** 创建每连接独占 64MB Fast Track 共享内存通道任务（0xFFFF0005）：标准 UTF-8 JSON 请求与回复 */
export class CreateFastChannelTask extends Task {
    static readonly kFlag = 0xffff0005;

    flag(): number {
        return CreateFastChannelTask.kFlag;
    }

    static buildEnvelope(version: number, id: number): Uint8Array | null {
        return encodeEnvelope({
            version,
            id,
            type: EnvelopeType.Request,
            ctrl: EnvelopeCtrl.ExpectReply,
            flag: CreateFastChannelTask.kFlag,
            payload: Task.encodeEmptyObject(),
        });
    }

    static encodeReply(stateCode: number, channelName: string): Uint8Array {
        return Task.encodeJson({
            stateCode: stateCode | 0,
            channelName: channelName ?? "",
        });
    }

    static decodeReply(payload?: Uint8Array | null): IFastChannelReply | null {
        const obj = Task.parseJsonObject(payload, false);
        if (obj === null || typeof obj.stateCode !== "number") {
            return null;
        }
        return {
            stateCode: obj.stateCode | 0,
            channelName: typeof obj.channelName === "string" ? obj.channelName : "",
        };
    }
}
