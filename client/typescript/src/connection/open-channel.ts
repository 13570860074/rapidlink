import type { Application } from "@/application/application";
import type { AdapterBinding } from "@/runtime-adapter";
import type { IClientHandshakeIdentity, IConnectChannelOptions, IRunHostApp } from "@/types/host";
import { EEventState } from "@/event/event.manager";
import { MAX_CONTROL_METADATA_BYTES } from "@/task/task";
import { coerceMetadataBytes } from "./host-discovery";

/** 直接连接和适配器注册共用握手、提前关闭和消息分发流程。 */
export function openChannel(
    application: Application,
    port: number,
    callback: (clientId: number, app: IRunHostApp | null) => void,
    optionsOrBeforeExpose?: IConnectChannelOptions | ((clientId: number, app: IRunHostApp) => boolean),
    registration?: { slot: AdapterBinding; completed: boolean },
): void {
    const opts: IConnectChannelOptions = typeof optionsOrBeforeExpose === "function"
        ? { onBeforeExpose: optionsOrBeforeExpose }
        : (optionsOrBeforeExpose ?? {});
    const metadata = opts.metadata !== undefined && opts.metadata !== null
        ? coerceMetadataBytes(opts.metadata)
        : undefined;
    if (metadata !== undefined && metadata.byteLength > MAX_CONTROL_METADATA_BYTES) {
        callback(0, null);
        return;
    }
    const identity: IClientHandshakeIdentity | undefined = metadata === undefined ? undefined : { metadata };
    const onBeforeExpose = opts.onBeforeExpose;

    const connectManager = application.connectManager();
    const eventManager = application.eventManager();
    connectManager.bindChannel(port, (clientId, connected) => {
        // 上一次失败的异步通知可能晚于同一对象的下一次注册。
        if (registration?.completed) {
            if (clientId && connected) connectManager.closeChannel(clientId);
            return;
        }
        const slot = registration?.slot;
        if (!clientId || !connected) {
            callback(0, null);
            return;
        }
        if (slot?.state === "cancelled") {
            connectManager.closeChannel(clientId);
            callback(0, null);
            return;
        }
        // 钩子可以发起初始化请求，也可以关闭通道或销毁 Runtime。
        let closed = false;
        let exposed = false;
        const { syncFlag, ...app } = connected;
        if (slot) {
            slot.connections = connectManager;
            slot.tasks = application.taskManager();
            slot.id = clientId;
            slot.host = app;
        }
        application.taskManager().prepareClient(clientId, app.envelopeProtoVersion, syncFlag === true, slot);
        connectManager.onClose(clientId, () => {
            closed = true;
            eventManager.emit(EEventState.kScriptHostBridge_Close, clientId, exposed);
        });
        connectManager.onMsg(clientId, (data: Uint8Array) => {
            if (!closed) {
                eventManager.emit(EEventState.kScriptHostBridge_RecvMsg, clientId, data);
            }
        });
        if (!closed && onBeforeExpose) {
            let accepted = false;
            try {
                accepted = onBeforeExpose(clientId, app);
            } catch {
                // 初始化钩子抛错与明确拒绝使用相同的失败路径。
            }
            if (!accepted && !closed) {
                connectManager.closeChannel(clientId);
            }
        }
        if (!closed) {
            exposed = true;
            if (slot) slot.state = "open";
            eventManager.emit(EEventState.kScriptHostBridge_Open, clientId, app.envelopeProtoVersion);
        }
        if (closed) {
            callback(0, null);
            return;
        }
        callback(clientId, app);
    }, false, identity);
}
