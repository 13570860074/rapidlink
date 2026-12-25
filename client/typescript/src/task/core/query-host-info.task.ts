import { encodeEnvelope, EnvelopeCtrl, EnvelopeType } from "@rapidlink/envelope";
import { Task } from "../task";
import { IHostWireInfo, InitHostTask } from "./init-host.task";

/** 查询宿主信息任务（0xFFFF0003）：发送标准 UTF-8 JSON "{}" 并解析宿主 JSON 信息 */
export class QueryHostInfoTask extends Task {
    static readonly kFlag = 0xffff0003;

    flag(): number {
        return QueryHostInfoTask.kFlag;
    }

    static buildEnvelope(version: number, id: number): Uint8Array | null {
        return encodeEnvelope({
            version,
            id,
            type: EnvelopeType.Request,
            ctrl: EnvelopeCtrl.ExpectReply,
            flag: QueryHostInfoTask.kFlag,
            payload: Task.encodeEmptyObject(),
        });
    }

    static decodeReply(payload?: Uint8Array | null): IHostWireInfo | null {
        return InitHostTask.decode(payload);
    }
}
