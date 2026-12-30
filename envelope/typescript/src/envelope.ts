/**
 * 独立的 Runtime Envelope 工具（固定前 4 字节为小端协议版本号，后续头部布局由具体协议版本定义；v1 为 48 字节定长 8 字节对齐信封头）。
 * 本模块不依赖业务协议，payload 始终视为不透明字节；JS 侧 id/seq 使用 53 位安全整数 number。
 */

import { EEnvelopeProtoVersion } from "./types/core.fields.js";

/** 所有协议版本固定的前 4 字节版本号前缀长度 */
const ENVELOPE_VERSION_SIZE: number = 4;

/** v1 协议信封头总字节长度 */
const ENVELOPE_HEADER_SIZE_V1: number = 48;

const TWO_POW_32 = 0x100000000;

/** 按字节读取小端整数，输入可以是从任意偏移开始的 Uint8Array 视图。 */
function readU16LE(b: Uint8Array, off: number): number {
    return b[off] | (b[off + 1] << 8);
}

function readU32LE(b: Uint8Array, off: number): number {
    return (b[off] | (b[off + 1] << 8) | (b[off + 2] << 16) | (b[off + 3] << 24)) >>> 0;
}

/** 任务 ID 和序号使用 number 表示，调用方还需检查结果是否为安全整数。 */
function readU64SafeLE(b: Uint8Array, off: number): number {
    const lo = readU32LE(b, off);
    const hi = readU32LE(b, off + 4);
    return hi === 0 ? lo : hi * TWO_POW_32 + lo;
}

/** 调用链和预留字段保留全部 64 位，不能先转为 number 再转回 bigint。 */
function readU64LE(bytes: Uint8Array, offset: number): bigint {
    const hi = readU32LE(bytes, offset + 4);
    const lo = BigInt(readU32LE(bytes, offset));
    return hi === 0 ? lo : (BigInt(hi) << 32n) | lo;
}

/** 在写入前拒绝负数和超过 64 位的值，避免静默截断。 */
function isU64(value: bigint): boolean {
    return typeof value === "bigint" && value >= 0n && value <= 0xffffffffffffffffn;
}

function writeU64LE(bytes: Uint8Array, offset: number, value: bigint): void {
    writeU32LE(bytes, offset, Number(value & 0xffffffffn));
    writeU32LE(bytes, offset + 4, Number(value >> 32n));
}

function writeU16LE(b: Uint8Array, off: number, value: number): void {
    b[off] = value & 0xff;
    b[off + 1] = (value >>> 8) & 0xff;
}

function writeU32LE(b: Uint8Array, off: number, value: number): void {
    b[off] = value & 0xff;
    b[off + 1] = (value >>> 8) & 0xff;
    b[off + 2] = (value >>> 16) & 0xff;
    b[off + 3] = (value >>> 24) & 0xff;
}

/** 拆分已经校验过的安全整数，高 32 位用除法提取，避免位运算丢失高位。 */
function writeU64SafeLE(b: Uint8Array, off: number, value: number): void {
    const lo = value >>> 0;
    const hi = value >= TWO_POW_32 ? (Math.floor(value / TWO_POW_32) >>> 0) : 0;
    writeU32LE(b, off, lo);
    writeU32LE(b, off + 4, hi);
}

/** 协议消息大类（互斥） */
export enum EnvelopeType {
    /** 普通任务，可单向发送或要求回复。 */
    Request = 1,
    /** 对请求、流或事件的回执，复用原消息的 id 和 seq。 */
    Response = 2,
    /** 流生命周期中的一帧，使用相同的 id 和不同的 seq。 */
    Stream = 3,
    /** 事件订阅、退订或触发，具体动作由控制位区分。 */
    Event = 4,
    /** 取消指定 ID 的调用。非零 seq 只针对对应帧。 */
    Cancel = 5,
}

/** 正交控制位图（与业务 flag 完全隔离） */
export enum EnvelopeCtrl {
    /** 无附加控制位。 */
    None = 0x0000,
    /** 打开流或登记、更新订阅，不能与 End 同时设置。 */
    Open = 0x0001,
    /** 结束流或注销事件订阅。 */
    End = 0x0002,
    /** 仅用于 Response，表示对端处理失败。 */
    Error = 0x0004,
    /** 发送端正在同步等待本帧回复，须同时设置 ExpectReply。 */
    Sync = 0x0008,
    /** 请求对端回复，适用于 Request、Stream 和 Event。 */
    ExpectReply = 0x0010,
}

const ALLOWED_CTRL_MASK_V1: number = EnvelopeCtrl.Open | EnvelopeCtrl.End | EnvelopeCtrl.ExpectReply | EnvelopeCtrl.Error | EnvelopeCtrl.Sync;

/** Envelope 编码入参接口（version 默认当前协议版本，ctrl 默认 None，seq 默认 0） */
export interface IEnvelope {
    /** 选择对应版本的包头布局，省略时使用当前协议版本。 */
    version?: number;
    /** 消息大类，决定哪些控制位组合有效。 */
    type: EnvelopeType;
    /** EnvelopeCtrl 位图。省略时使用 None。 */
    ctrl?: number;
    /** 任务、流或事件标识。需要回复的请求必须提供非零值。 */
    id: number;
    /** 帧序号。普通请求默认为 0，回复帧原样传回。 */
    seq?: number;
    /** 无符号 32 位业务标志，独立于协议控制位。 */
    flag: number;
    /** 不透明业务数据，包头中的长度由该数组的字节数计算。 */
    payload: Uint8Array;
}

/** 线格式附加字段，由运行时管理，不要求业务层填写。 */
export interface IWireEnvelope extends IEnvelope {
    /** 无符号 64 位调用链标识，允许同一链上的不同任务使用不同 id。 */
    causalityId?: bigint;
    /** 无符号 64 位预留值，省略时写入 0n。 */
    reserved?: bigint;
}

/** 按版本标量校验 Envelope 头部字段（无临时对象分配）。 */
function envelopeHeaderFieldsValid(version: number, type: number, ctrl: number, id: number, seq: number, flag: number, payloadLen: number): boolean {
    /** v1 */
    if (version === EEnvelopeProtoVersion.v1_0_0) {
        if ((ctrl | 0) !== ctrl || ctrl < 0 || ctrl > 0xffff || (ctrl & ~ALLOWED_CTRL_MASK_V1) !== 0 ||
            ((ctrl & EnvelopeCtrl.Sync) !== 0 && (ctrl & EnvelopeCtrl.ExpectReply) === 0)) {
            return false;
        }
        if (!Number.isSafeInteger(id) || id < 0) {
            return false;
        }
        if (!Number.isSafeInteger(seq) || seq < 0) {
            return false;
        }
        if ((flag >>> 0) !== flag) {
            return false;
        }

        switch (type) {
            case EnvelopeType.Request:
                if ((ctrl & (EnvelopeCtrl.Open | EnvelopeCtrl.End | EnvelopeCtrl.Error)) !== 0) {
                    return false;
                }
                if ((ctrl & EnvelopeCtrl.ExpectReply) !== 0 && id === 0) {
                    return false;
                }
                break;
            case EnvelopeType.Response:
                if (id === 0 || (ctrl & ~EnvelopeCtrl.Error) !== 0) {
                    return false;
                }
                break;
            case EnvelopeType.Stream:
            case EnvelopeType.Event:
                if (id === 0) {
                    return false;
                }
                if ((ctrl & EnvelopeCtrl.Error) !== 0) {
                    return false;
                }
                if ((ctrl & (EnvelopeCtrl.Open | EnvelopeCtrl.End)) === (EnvelopeCtrl.Open | EnvelopeCtrl.End)) {
                    return false;
                }
                break;
            case EnvelopeType.Cancel:
                if (id === 0 || ctrl !== EnvelopeCtrl.None) {
                    return false;
                }
                break;
            default:
                return false;
        }

        if ((payloadLen >>> 0) !== payloadLen || payloadLen > 0xffffffff - ENVELOPE_HEADER_SIZE_V1) {
            return false;
        }
        return true;
    }
    return false;
}

/** 当前默认 Envelope 协议版本（与 C++ envelope_proto_version 对齐）。 */
export function envelopeProtoVersion(): number {
    return EEnvelopeProtoVersion.v1_0_0;
}

/** 获取头部长度 */
export function envelopeHeaderSize(version: number = 0): number {
    const targetVersion = version === 0 ? envelopeProtoVersion() : version;

    /** v1 */
    if (targetVersion === EEnvelopeProtoVersion.v1_0_0) {
        return ENVELOPE_HEADER_SIZE_V1;
    }
    return 0;
}

/** 读取包头前 4 字节版本；不足 4 字节时返回 0。 */
export function envelopePayloadVersion(data: Uint8Array | null | undefined): number {
    if (!(data instanceof Uint8Array) || data.byteLength < ENVELOPE_VERSION_SIZE) {
        return 0;
    }
    return readU32LE(data, 0);
}

/** 读取包头消息类型；版本不支持或对应版本包头不完整时返回 0。 */
export function envelopePayloadType(data: Uint8Array | null | undefined): number {
    if (!(data instanceof Uint8Array) || data.byteLength < ENVELOPE_VERSION_SIZE) {
        return 0;
    }
    const version = readU32LE(data, 0);

    /** v1 */
    if (version === EEnvelopeProtoVersion.v1_0_0 && data.byteLength >= ENVELOPE_HEADER_SIZE_V1) {
        return readU16LE(data, 4);
    }
    return 0;
}

/** 读取包头控制位图；版本不支持或对应版本包头不完整时返回 0。 */
export function envelopePayloadCtrl(data: Uint8Array | null | undefined): number {
    if (!(data instanceof Uint8Array) || data.byteLength < ENVELOPE_VERSION_SIZE) {
        return 0;
    }
    const version = readU32LE(data, 0);

    /** v1 */
    if (version === EEnvelopeProtoVersion.v1_0_0 && data.byteLength >= ENVELOPE_HEADER_SIZE_V1) {
        return readU16LE(data, 6);
    }
    return 0;
}

/** 读取包头 id；版本不支持、包头不完整或超出安全整数范围时返回 0。 */
export function envelopePayloadId(data: Uint8Array | null | undefined): number {
    if (!(data instanceof Uint8Array) || data.byteLength < ENVELOPE_VERSION_SIZE) {
        return 0;
    }
    const version = readU32LE(data, 0);

    /** v1 */
    if (version === EEnvelopeProtoVersion.v1_0_0 && data.byteLength >= ENVELOPE_HEADER_SIZE_V1) {
        const id = readU64SafeLE(data, 8);
        return Number.isSafeInteger(id) ? id : 0;
    }
    return 0;
}

/** 读取包头流帧序号 seq；版本不支持、包头不完整或超出安全整数范围时返回 0。 */
export function envelopePayloadSeq(data: Uint8Array | null | undefined): number {
    if (!(data instanceof Uint8Array) || data.byteLength < ENVELOPE_VERSION_SIZE) {
        return 0;
    }
    const version = readU32LE(data, 0);

    /** v1 */
    if (version === EEnvelopeProtoVersion.v1_0_0 && data.byteLength >= ENVELOPE_HEADER_SIZE_V1) {
        const seq = readU64SafeLE(data, 16);
        return Number.isSafeInteger(seq) ? seq : 0;
    }
    return 0;
}

/** 读取包头 flag；版本不支持或对应版本包头不完整时返回 0。 */
export function envelopePayloadFlag(data: Uint8Array | null | undefined): number {
    if (!(data instanceof Uint8Array) || data.byteLength < ENVELOPE_VERSION_SIZE) {
        return 0;
    }
    const version = readU32LE(data, 0);

    /** v1 */
    if (version === EEnvelopeProtoVersion.v1_0_0 && data.byteLength >= ENVELOPE_HEADER_SIZE_V1) {
        return readU32LE(data, 40);
    }
    return 0;
}

/** 读取包头声明的负载长度；版本不支持或对应版本包头不完整时返回 0。 */
export function envelopePayloadLen(data: Uint8Array | null | undefined): number {
    if (!(data instanceof Uint8Array) || data.byteLength < ENVELOPE_VERSION_SIZE) {
        return 0;
    }
    const version = readU32LE(data, 0);

    /** v1 */
    if (version === EEnvelopeProtoVersion.v1_0_0 && data.byteLength >= ENVELOPE_HEADER_SIZE_V1) {
        return readU32LE(data, 44);
    }
    return 0;
}

/** 完整编码与就地编码共用同一份 V1 字段布局。 */
function writeHeaderV1(target: Uint8Array, version: number, type: EnvelopeType, ctrl: number, id: number, seq: number,
    causalityId: bigint, reserved: bigint, flag: number, payloadLen: number): void {
    writeU32LE(target, 0, version);
    writeU16LE(target, 4, type);
    writeU16LE(target, 6, ctrl);
    writeU64SafeLE(target, 8, id);
    writeU64SafeLE(target, 16, seq);
    writeU64LE(target, 24, causalityId);
    writeU64LE(target, 32, reserved);
    writeU32LE(target, 40, flag);
    writeU32LE(target, 44, payloadLen);
}

/**
 * 按指定协议版本将信封头直接写入目标缓冲区起始位置（零对象分配、零 DataView）。
 * 适用于已就地复用发送缓冲区的同步热路径。
 */
export function writeEnvelopeHeader(target: Uint8Array, type: EnvelopeType, ctrl: number, id: number, seq: number,
    flag: number, payloadLen: number, version: number = envelopeProtoVersion(), causalityId: bigint = 0n, reserved: bigint = 0n): boolean {
    if (!(target instanceof Uint8Array)) {
        return false;
    }

    /** v1 */
    if (version === EEnvelopeProtoVersion.v1_0_0) {
        if (target.byteLength < ENVELOPE_HEADER_SIZE_V1 || !isU64(causalityId) || !isU64(reserved) ||
            !envelopeHeaderFieldsValid(version, type, ctrl, id, seq, flag, payloadLen)
        ) {
            return false;
        }

        writeHeaderV1(target, version, type, ctrl, id, seq, causalityId, reserved, flag, payloadLen);
        return true;
    }
    return false;
}

/**
 * 先读取前 4 字节版本号，再按对应版本校验完整信封帧头部并返回负载零拷贝视图（零 IEnvelope 对象分配、零 DataView）。
 * 可选传入 byteLength（复用大缓冲时有效字节数）、expectedType 与 expectedId 一步完成匹配校验。
 */
export function readEnvelopePayload(bytes: Uint8Array, byteLength?: number, expectedType?: EnvelopeType, expectedId?: number): Uint8Array | null {
    if (!(bytes instanceof Uint8Array)) {
        return null;
    }
    const frameLength = byteLength !== undefined ? byteLength : bytes.byteLength;
    if (frameLength < ENVELOPE_VERSION_SIZE || frameLength > bytes.byteLength) {
        return null;
    }

    /** 获得版本 */
    const version = readU32LE(bytes, 0);

    /** v1 */
    if (version === EEnvelopeProtoVersion.v1_0_0 && frameLength >= ENVELOPE_HEADER_SIZE_V1) {
        const type = readU16LE(bytes, 4);
        if (expectedType !== undefined && type !== expectedType) {
            return null;
        }
        const ctrl = readU16LE(bytes, 6);
        const id = readU64SafeLE(bytes, 8);
        if (expectedId !== undefined && id !== expectedId) {
            return null;
        }
        const seq = readU64SafeLE(bytes, 16);
        const flag = readU32LE(bytes, 40);
        const payloadLen = readU32LE(bytes, 44);
        if (payloadLen !== frameLength - ENVELOPE_HEADER_SIZE_V1) {
            return null;
        }
        if (!envelopeHeaderFieldsValid(version, type, ctrl, id, seq, flag, payloadLen)) {
            return null;
        }
        return bytes.subarray(ENVELOPE_HEADER_SIZE_V1, frameLength);
    }
    return null;
}

/** 编码完整帧，字段非法时返回 null。复用缓冲区足够大时返回其有效区间，后续写入会覆盖该视图。 */
export function encodeEnvelope(input: IWireEnvelope, reuseBuffer?: Uint8Array): Uint8Array | null {
    if (input === null || input === undefined || !(input.payload instanceof Uint8Array)) {
        return null;
    }
    const version = input.version !== undefined && input.version !== null ? input.version : envelopeProtoVersion();

    /** v1 */
    if (version === EEnvelopeProtoVersion.v1_0_0) {
        const ctrl = input.ctrl !== undefined && input.ctrl !== null ? input.ctrl : EnvelopeCtrl.None;
        const seq = input.seq !== undefined && input.seq !== null ? input.seq : 0;
        const payloadLen = input.payload.byteLength;
        const { causalityId = 0n, reserved = 0n } = input;
        if (!isU64(causalityId) || !isU64(reserved) ||
            !envelopeHeaderFieldsValid(version, input.type, ctrl, input.id, seq, input.flag, payloadLen)) {
            return null;
        }
        const totalSize = ENVELOPE_HEADER_SIZE_V1 + payloadLen;
        const bytes = reuseBuffer instanceof Uint8Array && reuseBuffer.byteLength >= totalSize
            ? reuseBuffer
            : new Uint8Array(totalSize);
        // 载荷可能与目标缓冲区共享存储，先移动载荷再覆盖头部。
        if (payloadLen > 0) {
            bytes.set(input.payload, ENVELOPE_HEADER_SIZE_V1);
        }

        writeHeaderV1(bytes, version, input.type, ctrl, input.id, seq, causalityId, reserved, input.flag, payloadLen);
        return bytes === reuseBuffer ? bytes.subarray(0, totalSize) : bytes;
    }
    return null;
}

/** 校验并解码一帧，失败返回 null。payload 直接引用输入数组，复用输入前应复制需要保留的数据。 */
export function decodeEnvelope(bytes: Uint8Array): Required<IWireEnvelope> | null {
    if (!(bytes instanceof Uint8Array) || bytes.byteLength < ENVELOPE_VERSION_SIZE) {
        return null;
    }

    /** 获得版本 */
    const version = readU32LE(bytes, 0);

    /** v1 */
    if (version === EEnvelopeProtoVersion.v1_0_0 && bytes.byteLength >= ENVELOPE_HEADER_SIZE_V1) {
        const type = readU16LE(bytes, 4);
        const ctrl = readU16LE(bytes, 6);
        const id = readU64SafeLE(bytes, 8);
        const seq = readU64SafeLE(bytes, 16);
        const flag = readU32LE(bytes, 40);
        const payloadLen = readU32LE(bytes, 44);
        if (payloadLen === bytes.byteLength - ENVELOPE_HEADER_SIZE_V1) {
            if (envelopeHeaderFieldsValid(version, type, ctrl, id, seq, flag, payloadLen)) {
                const causalityId = readU64LE(bytes, 24);
                const reserved = readU64LE(bytes, 32);
                return { version, type, ctrl, id, seq, causalityId, reserved, flag, payload: bytes.subarray(ENVELOPE_HEADER_SIZE_V1) };
            }
        }
    }
    return null;
}
