import { EnvelopeCtrl, EnvelopeType, type IWireEnvelope } from "@rapidlink/envelope";
import {
    RuntimeStreamType,
    type IRuntimeCancelOptions, type IRuntimeEnvelope, type IRuntimeEventOptions, type IRuntimeReplyOptions,
    type IRuntimeSendOptions, type IRuntimeStreamOptions, type IRuntimeSubscriptionOptions,
    type IRuntimeTaskOptions, type IRuntimeWaitOptions,
} from "@/types/message";

/** 仅允许业务控制位进入回调，新增协议控制位时也不会自动暴露给调用方。 */
const businessCtrl = EnvelopeCtrl.Open | EnvelopeCtrl.End | EnvelopeCtrl.Error | EnvelopeCtrl.ExpectReply;

/** 与 Host 的 runtime_message_view 一致，调度字段只保留在原始帧中。 */
export function businessEnvelope({ type, ctrl, id, seq, flag, payload }: Required<IWireEnvelope>): IRuntimeEnvelope {
    return { type, ctrl: ctrl & businessCtrl, id, seq, flag, payload };
}

/** 运行时检查 JS 传入的消息种类，避免为回复和取消帧再次登记等待。 */
export function canWaitForReply(message: IRuntimeSendOptions): message is IRuntimeWaitOptions {
    return message.type === EnvelopeType.Request || message.type === EnvelopeType.Stream || message.type === EnvelopeType.Event;
}

/** 只复制普通任务的业务字段，调用者传入的额外属性不能改变调度方式。 */
export function taskMessage({ flag, payload }: IRuntimeTaskOptions): IRuntimeWaitOptions {
    return { type: EnvelopeType.Request, flag, payload };
}

/** 将流阶段转换为协议控制位。非法阶段和缺少 ID 的后续帧在编码前拒绝。 */
export function streamMessage(options: IRuntimeStreamOptions): IRuntimeWaitOptions | null {
    const { taskId: id, flag, payload } = options;
    if (options.type === RuntimeStreamType.Open) {
        return { type: EnvelopeType.Stream, ctrl: EnvelopeCtrl.Open, id, flag, payload };
    }
    // JS 调用者也只能传入有效的流阶段，不能把协议控制位当作流阶段。
    const { type = RuntimeStreamType.Frame } = options;
    if (id === undefined || (type !== RuntimeStreamType.Frame && type !== RuntimeStreamType.End)) {
        return null;
    }
    const ctrl = type === RuntimeStreamType.End ? EnvelopeCtrl.End : EnvelopeCtrl.None;
    return { type: EnvelopeType.Stream, ctrl, id, flag, payload };
}

/** OPEN 既可分配新订阅 ID，也可用原 ID 更新宿主侧过滤参数。 */
export function subscriptionMessage({ eventId, flag, payload }: IRuntimeSubscriptionOptions): IRuntimeWaitOptions {
    return { type: EnvelopeType.Event, ctrl: EnvelopeCtrl.Open, id: eventId, flag, payload };
}

/** 触发与退订使用相同的事件 ID，只有退订携带 End。 */
export function eventMessage({ eventId, flag, payload }: IRuntimeEventOptions, end = false): IRuntimeWaitOptions {
    return { type: EnvelopeType.Event, ctrl: end ? EnvelopeCtrl.End : EnvelopeCtrl.None, id: eventId, flag, payload };
}

/** 正常回复与错误回复均使用入站帧的 ID 和序号，调用链由回复表补齐。 */
export function replyMessage({ taskId, seq, payload }: IRuntimeReplyOptions, error = false): IRuntimeSendOptions {
    return { type: EnvelopeType.Response, ctrl: error ? EnvelopeCtrl.Error : EnvelopeCtrl.None, id: taskId, seq, payload };
}

/** 保留目标序号，未指定序号时由编码器写入 0，表示整项取消。 */
export function cancelMessage({ taskId, seq, payload }: IRuntimeCancelOptions): IRuntimeSendOptions {
    return { type: EnvelopeType.Cancel, id: taskId, seq, payload };
}
