import { encodeEnvelope, EnvelopeCtrl, EnvelopeType } from "@rapidlink/envelope";
import { Task } from "../task";

/** 关闭每连接独占 64MB Fast Track 共享内存通道任务（0xFFFF0006）：标准 UTF-8 JSON "{}" */
export class CloseFastChannelTask extends Task {
    static readonly kFlag = 0xffff0006;

    flag(): number {
        return CloseFastChannelTask.kFlag;
    }

    static buildEnvelope(version: number, id: number): Uint8Array | null {
        return encodeEnvelope({
            version,
            id,
            type: EnvelopeType.Request,
            ctrl: EnvelopeCtrl.None,
            flag: CloseFastChannelTask.kFlag,
            payload: Task.encodeEmptyObject(),
        });
    }
}
