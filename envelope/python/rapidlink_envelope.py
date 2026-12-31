"""独立的 RapidLink Envelope v1 编解码器。仅使用标准库，载荷始终按字节处理。"""

from enum import IntEnum, IntFlag
from struct import Struct
from typing import NamedTuple, Optional, Tuple, Union

__all__ = [
    "PROTO_VERSION", "HEADER_SIZE", "EnvelopeType", "EnvelopeCtrl", "EnvelopeHeader",
    "header_size", "read_header", "write_header", "encode", "decode",
]

PROTO_VERSION = 1
# 显式小端，无平台对齐填充。payload_len 只记录线上长度，进程内指针不参与编码。
_WIRE = Struct("<IHHQQQQII")
HEADER_SIZE = _WIRE.size
_MAX_PAYLOAD = 0xFFFFFFFF - HEADER_SIZE
_MAX_U64 = (1 << 64) - 1
_Buffer = Union[bytes, bytearray, memoryview]
_Destination = Union[bytearray, memoryview]


class EnvelopeType(IntEnum):
    REQUEST = 1
    RESPONSE = 2
    STREAM = 3
    EVENT = 4
    CANCEL = 5


class EnvelopeCtrl(IntFlag):
    NONE = 0
    OPEN = 0x01
    END = 0x02
    ERROR = 0x04
    SYNC = 0x08
    EXPECT_REPLY = 0x10


class EnvelopeHeader(NamedTuple):
    """载荷长度由编码器计算。与 TypeScript 通信时，id 和 seq 应在 53 位安全整数范围内。"""

    type: int
    id: int
    flag: int = 0
    ctrl: int = 0
    seq: int = 0
    causality_id: int = 0
    reserved: int = 0
    version: int = PROTO_VERSION


def header_size(version: int = 0) -> int:
    """0 仅用于查询默认版本，线上版本必须为 1。"""
    return HEADER_SIZE if version in (0, PROTO_VERSION) else 0


def _bytes_view(data: _Buffer) -> memoryview:
    # 以字节计数并保留切片偏移，避免多字节元素的 len 与实际大小不符。
    view = data if isinstance(data, memoryview) else memoryview(data)
    if not view.c_contiguous:
        raise ValueError("expected a contiguous buffer")
    return view if view.ndim == 1 and view.format == "B" else view.cast("B")


def _source(data: _Buffer) -> _Buffer:
    # bytes 和 bytearray 已按字节索引，直接交给 struct 即可。
    return data if isinstance(data, (bytes, bytearray)) else _bytes_view(data)


def _writable_view(data: _Destination) -> memoryview:
    view = _bytes_view(data)
    if view.readonly:
        raise ValueError("expected a writable buffer")
    return view


# 解包直接得到普通整数。这里沿用协议位值，避免在每帧校验时构造 IntFlag 对象。
_OPEN = int(EnvelopeCtrl.OPEN)
_END = int(EnvelopeCtrl.END)
_ERROR = int(EnvelopeCtrl.ERROR)
_SYNC = int(EnvelopeCtrl.SYNC)
_EXPECT = int(EnvelopeCtrl.EXPECT_REPLY)
_ALLOWED = _OPEN | _END | _ERROR | _SYNC | _EXPECT
_LIFECYCLE = _OPEN | _END


def _valid(message_type: int, ctrl: int, task_id: int) -> bool:
    if ctrl & ~_ALLOWED or (ctrl & _SYNC and not ctrl & _EXPECT):
        return False
    if message_type == EnvelopeType.REQUEST:
        return not ctrl & (_LIFECYCLE | _ERROR) and (task_id != 0 or not ctrl & _EXPECT)
    if task_id == 0:
        return False
    if message_type == EnvelopeType.RESPONSE:
        return not ctrl & ~_ERROR
    if message_type == EnvelopeType.STREAM or message_type == EnvelopeType.EVENT:
        return not ctrl & _ERROR and (ctrl & _LIFECYCLE) != _LIFECYCLE
    return message_type == EnvelopeType.CANCEL and ctrl == 0


def _check(header: EnvelopeHeader, size: int) -> None:
    # 写入前检查所有字段，保证参数错误不会覆盖调用方的缓冲区。
    if not isinstance(header, EnvelopeHeader):
        raise TypeError("expected EnvelopeHeader")
    if not isinstance(size, int):
        raise TypeError("payload length must be an integer")
    for field in header:
        if not isinstance(field, int):
            raise TypeError("header fields must be integers")
    kind, task_id, flag, ctrl, seq, cause, reserved, version = header
    if (version != PROTO_VERSION or not 0 <= size <= _MAX_PAYLOAD
            or not 0 <= flag <= 0xFFFFFFFF or not 0 <= task_id <= _MAX_U64
            or not 0 <= seq <= _MAX_U64 or not 0 <= cause <= _MAX_U64
            or not 0 <= reserved <= _MAX_U64 or not _valid(kind, int(ctrl), task_id)):
        raise ValueError("invalid Envelope v1 header")


def _write(target: memoryview, header: EnvelopeHeader, size: int) -> None:
    _WIRE.pack_into(target, 0, header.version, header.type, header.ctrl, header.id, header.seq,
                    header.causality_id, header.reserved, header.flag, size)


def write_header(header: EnvelopeHeader, payload_len: int, destination: _Destination) -> int:
    """仅写入包头，返回写入字节数。适用于包头和载荷分开发送的场景。"""
    _check(header, payload_len)
    target = _writable_view(destination)
    if len(target) < HEADER_SIZE:
        raise ValueError("insufficient header capacity")
    _write(target, header, payload_len)
    return HEADER_SIZE


def encode(header: EnvelopeHeader, payload: _Buffer = b"",
           buffer: Optional[_Destination] = None) -> _Destination:
    """返回一帧。复用可写缓冲区时返回有效区间的视图，未传或容量不足时返回新 bytearray。"""
    source = _source(payload)
    size = len(source)
    _check(header, size)
    total = HEADER_SIZE + size
    target = _writable_view(buffer) if buffer is not None else None
    if target is None or len(target) < total:
        frame: _Destination = bytearray(total)
        target = memoryview(frame)
    else:
        frame = target if len(target) == total else target[:total]

    # 源载荷可能借用目标的开头，先移动载荷再覆盖包头。
    if size:
        target[HEADER_SIZE:total] = source
    _write(target, header, size)
    return frame


def read_header(data: _Buffer) -> Optional[Tuple[EnvelopeHeader, int]]:
    """只校验包头，返回 (header, 声明的载荷长度)。不要求载荷已到齐。"""
    return _read_header(_source(data))


def _read_header(view: _Buffer) -> Optional[Tuple[EnvelopeHeader, int]]:
    if len(view) < HEADER_SIZE:
        return None
    version, kind, ctrl, task_id, seq, cause, reserved, flag, size = _WIRE.unpack_from(view)
    if version != PROTO_VERSION or size > _MAX_PAYLOAD or not _valid(kind, ctrl, task_id):
        return None
    return EnvelopeHeader(kind, task_id, flag, ctrl, seq, cause, reserved, version), size


def decode(frame: _Buffer) -> Optional[Tuple[EnvelopeHeader, memoryview]]:
    """校验恰好一帧，失败返回 None。载荷借用输入，复用输入前可用 bytes(payload) 保留结果。"""
    view = _bytes_view(frame)
    result = _read_header(view)
    if result is None or result[1] != len(view) - HEADER_SIZE:
        return None
    return result[0], view[HEADER_SIZE:]
