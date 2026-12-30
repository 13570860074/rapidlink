import { envelopeProtoVersion } from "@rapidlink/envelope";
import type { IClientHandshakeIdentity, IConnectedHostApp } from "@/types/host";
import { InitClientTask } from "@/task/core/init-client.task";
import { InitHostTask } from "@/task/core/init-host.task";

/** 构造客户端初始化握手信封（委托 InitClientTask，供 BrowserConnectService 与 WasmConnectService 共用） */
export function buildInitClientEnvelope(version: number, identity?: IClientHandshakeIdentity): Uint8Array | null {
    return InitClientTask.buildEnvelope(version, identity);
}

/** 解析宿主发来的初始化握手包（委托 InitHostTask）；非初始化包或解析失败返回 null */
export function parseInitHostEnvelope(
    data: Uint8Array,
): { version: number; clientId: number; app: IConnectedHostApp | null } | null {
    return InitHostTask.parseEnvelope(data);
}

/** 浏览器与 WASM 使用同一份握手身份，调用方显式指定的进程号优先。 */
function resolveHandshakeIdentity(identity?: IClientHandshakeIdentity): IClientHandshakeIdentity | undefined {
    if (identity?.processId !== undefined || typeof process === "undefined" || typeof process.pid !== "number") {
        return identity;
    }
    return { ...identity, processId: process.pid >>> 0 };
}

/** 两端首发本地最高版本，只有收到较低版本的有效 InitHost 时才补发 InitClient。 */
export class ClientHandshake {
    private readonly version = envelopeProtoVersion();
    private readonly identity?: IClientHandshakeIdentity;

    constructor(identity: IClientHandshakeIdentity | undefined, private readonly send: (frame: Uint8Array) => boolean | void) {
        this.identity = resolveHandshakeIdentity(identity);
    }

    start(): boolean {
        return this.sendHello(this.version);
    }

    /** null 表示继续等候可解码的首包，app 为空表示握手失败。 */
    receive(data: Uint8Array): ReturnType<typeof parseInitHostEnvelope> {
        const hello = parseInitHostEnvelope(data);
        if (!hello || hello.version > this.version) {
            return null;
        }
        if (hello.app && hello.version < this.version && !this.sendHello(hello.version)) {
            return { ...hello, app: null };
        }
        return hello;
    }

    private sendHello(version: number): boolean {
        const frame = buildInitClientEnvelope(version, this.identity);
        return frame !== null && this.send(frame) !== false;
    }
}
