r"""RapidLink Runtime Host ctypes 绑定（与 C++ / TypeScript / C# RuntimeHost 心智严格统一）。"""
import ctypes
import threading
from dataclasses import dataclass
from enum import IntEnum, IntFlag
from ctypes import CFUNCTYPE, POINTER, c_char_p, c_int32, c_uint8, c_uint16, c_uint32, c_uint64, c_void_p

# ABI 与 Envelope 协议版本常量
ABI_VERSION = 1
ENVELOPE_VERSION = 1
_HEADER_SIZE_V1 = 48


class MessageType(IntEnum):
    """信封消息类型（对齐 runtime_message_type_t）。"""
    REQUEST = 1
    RESPONSE = 2
    STREAM = 3
    EVENT = 4
    CANCEL = 5


MESSAGE_REQUEST = int(MessageType.REQUEST)
MESSAGE_RESPONSE = int(MessageType.RESPONSE)
MESSAGE_STREAM = int(MessageType.STREAM)
MESSAGE_CANCEL = int(MessageType.CANCEL)
MESSAGE_EVENT = int(MessageType.EVENT)


def envelope_header_size(version=0):
    """获取头部长度（输入 0 或省略返回当前协议版本的头部长度，不支持的版本返回 0）。"""
    target_version = ENVELOPE_VERSION if version == 0 else version
    return _HEADER_SIZE_V1 if target_version == ENVELOPE_VERSION else 0


class EnvelopeCtrl(IntFlag):
    """信封控制位掩码（对齐 runtime_envelope_ctrl_t）。"""
    NONE = 0x0000
    OPEN = 0x0001
    END = 0x0002
    ERROR = 0x0004
    EXPECT_REPLY = 0x0010


class StreamType(IntEnum):
    """流消息阶段枚举（普通数据帧 / 打开新流 / 结束流）。"""
    FRAME = 0
    OPEN = 1
    END = 2


@dataclass(frozen=True)
class InitOptions:
    """运行时初始化配置（对齐 runtime_init_options_t）。"""
    host_type: object = None
    metadata: object = None


@dataclass(frozen=True)
class HostInfo:
    """本机在线宿主发现记录快照（对齐 runtime_host_info_t）。"""
    host_port: int
    process_id: int
    envelope_proto_version: int = ENVELOPE_VERSION
    host_type: str = ""
    metadata: bytes = b""

    def __post_init__(self):
        object.__setattr__(self, "metadata", bytes(self.metadata))


@dataclass(frozen=True)
class ClientInfo:
    """已连接客户端身份快照（对齐 runtime_client_info_t）。"""
    client_id: int
    process_id: int = 0
    envelope_proto_version: int = ENVELOPE_VERSION
    metadata: bytes = b""

    def __post_init__(self):
        object.__setattr__(self, "metadata", bytes(self.metadata))


@dataclass(frozen=True)
class Envelope:
    """回调或同步调用交付的业务消息，载荷已复制为 Python bytes。"""
    id: int
    type: int = MESSAGE_REQUEST
    ctrl: int = int(EnvelopeCtrl.NONE)
    flag: int = 0
    payload: bytes = b""
    seq: int = 0

    def __post_init__(self):
        object.__setattr__(self, "payload", bytes(self.payload))

    @property
    def payload_len(self):
        """返回业务载荷字节长度。"""
        return len(self.payload)


@dataclass(frozen=True)
class TaskOptions:
    """发送普通任务请求的参数（对齐 runtime_task_options_t）。"""
    client_id: int
    flag: int = 0
    payload: bytes = b""

    def __post_init__(self):
        if not 0 <= self.client_id <= 0xffffffff or not 0 <= self.flag <= 0xffffffff:
            raise ValueError("client_id and flag must be uint32")
        object.__setattr__(self, "payload", bytes(self.payload))
        if len(self.payload) > 0xffffffff - envelope_header_size():
            raise ValueError("payload too large")


@dataclass(frozen=True)
class StreamOptions:
    """发送流式消息的参数（对齐 runtime_stream_options_t）。"""
    client_id: int
    task_id: int = 0
    flag: int = 0
    payload: bytes = b""
    stream_type: int = int(StreamType.FRAME)

    def __post_init__(self):
        if not 0 <= self.client_id <= 0xffffffff or not 0 <= self.task_id <= 0xffffffffffffffff:
            raise ValueError("invalid client_id or task_id")
        if not 0 <= self.flag <= 0xffffffff:
            raise ValueError("flag must be uint32")
        if int(self.stream_type) not in (int(StreamType.FRAME), int(StreamType.OPEN), int(StreamType.END)):
            raise ValueError("invalid stream_type")
        object.__setattr__(self, "payload", bytes(self.payload))
        if len(self.payload) > 0xffffffff - envelope_header_size():
            raise ValueError("payload too large")


@dataclass(frozen=True)
class ReplyOptions:
    """回复任务、流消息或事件的参数（对齐 runtime_reply_options_t）。"""
    client_id: int
    task_id: int
    payload: bytes = b""
    seq: int = 0

    def __post_init__(self):
        if not 0 <= self.client_id <= 0xffffffff or not 0 < self.task_id <= 0xffffffffffffffff:
            raise ValueError("invalid client_id or task_id")
        if not 0 <= self.seq <= 0xffffffffffffffff:
            raise ValueError("seq must be uint64")
        object.__setattr__(self, "payload", bytes(self.payload))
        if len(self.payload) > 0xffffffff - envelope_header_size():
            raise ValueError("payload too large")


@dataclass(frozen=True)
class CancelOptions:
    """取消任务或流的参数（对齐 runtime_cancel_options_t）。"""
    client_id: int
    task_id: int
    payload: bytes = b""
    seq: int = 0

    def __post_init__(self):
        if not 0 <= self.client_id <= 0xffffffff or not 0 < self.task_id <= 0xffffffffffffffff:
            raise ValueError("invalid client_id or task_id")
        if not 0 <= self.seq <= 0xffffffffffffffff:
            raise ValueError("seq must be uint64")
        object.__setattr__(self, "payload", bytes(self.payload))


@dataclass(frozen=True)
class EventOptions:
    """触发指定事件订阅的参数（对齐 runtime_event_options_t）。"""
    client_id: int
    event_id: int
    payload: bytes = b""

    def __post_init__(self):
        if not 0 <= self.client_id <= 0xffffffff or not 0 < self.event_id <= 0xffffffffffffffff:
            raise ValueError("invalid event options")
        object.__setattr__(self, "payload", bytes(self.payload))
        if len(self.payload) > 0xffffffff - envelope_header_size():
            raise ValueError("payload too large")


@dataclass(frozen=True)
class EventItem:
    """查询到的单条活跃事件订阅快照（对齐 runtime_event_item_t）。"""
    client_id: int
    id: int
    type: int = MESSAGE_EVENT
    ctrl: int = int(EnvelopeCtrl.OPEN)
    flag: int = 0
    payload: bytes = b""
    seq: int = 0

    def __post_init__(self):
        object.__setattr__(self, "payload", bytes(self.payload))

    @property
    def payload_len(self):
        """返回订阅参数载荷字节长度。"""
        return len(self.payload)


@dataclass(frozen=True)
class RuntimeCallbacks:
    """运行时入站事件监听回调集合（对齐 runtime_callbacks_t）。"""
    # 握手完成后可通过 client_info 读取客户端身份。
    on_open: object = None
    # 已完成订阅清理，返回前仍可查询刚断开的客户端。
    on_close: object = None
    # 普通任务。带 EXPECT_REPLY 的请求需要按原 id 回复。
    on_task: object = None
    # 同一条流上的多次发送由 seq 区分，回复时同时带回 id 和 seq。
    on_stream: object = None
    # OPEN 为订阅或更新，END 为退订或断连，其他事件帧表示触发。
    on_event: object = None
    # 未由专属等待处理的取消通知。
    on_cancel: object = None
    # 异步调用未提供专属回调时接收对应回复。
    on_reply: object = None


# ==================== ctypes 原生 C ABI 结构体映射（8 字节对齐） ====================

# 对齐 runtime_envelope_t 的内存布局。线上版本、调用链和预留字段由原生层处理。
class _NativeEnvelope(ctypes.Structure):
    _pack_ = 8
    _fields_ = [
        ("type", c_uint16), ("ctrl", c_uint16),
        ("id", c_uint64), ("seq", c_uint64),
        ("flag", c_uint32), ("payloadLen", c_uint32), ("payload", POINTER(c_uint8)),
    ]


class _NativeTaskOptions(ctypes.Structure):
    _pack_ = 8
    _fields_ = [
        ("clientId", c_uint32), ("flag", c_uint32),
        ("payloadLen", c_uint32), ("payload", POINTER(c_uint8)),
    ]


class _NativeStreamOptions(ctypes.Structure):
    _pack_ = 8
    _fields_ = [
        ("clientId", c_uint32), ("taskId", c_uint64), ("flag", c_uint32), ("type", c_uint8),
        ("payloadLen", c_uint32), ("payload", POINTER(c_uint8)),
    ]


class _NativeReplyOptions(ctypes.Structure):
    _pack_ = 8
    _fields_ = [
        ("clientId", c_uint32), ("taskId", c_uint64), ("seq", c_uint64),
        ("payloadLen", c_uint32), ("payload", POINTER(c_uint8)),
    ]


class _NativeCancelOptions(ctypes.Structure):
    _pack_ = 8
    _fields_ = [
        ("clientId", c_uint32), ("taskId", c_uint64), ("seq", c_uint64),
        ("payloadLen", c_uint32), ("payload", POINTER(c_uint8)),
    ]


class _NativeEventOptions(ctypes.Structure):
    _pack_ = 8
    _fields_ = [
        ("clientId", c_uint32), ("eventId", c_uint64),
        ("payloadLen", c_uint32), ("payload", POINTER(c_uint8)),
    ]


class _NativeEventItem(ctypes.Structure):
    _pack_ = 8
    _fields_ = [
        ("clientId", c_uint32),
        ("type", c_uint16),
        ("ctrl", c_uint16),
        ("id", c_uint64),
        ("seq", c_uint64),
        ("flag", c_uint32),
        ("payloadLen", c_uint32),
        ("payload", POINTER(c_uint8)),
    ]


class _NativeInitOptions(ctypes.Structure):
    _pack_ = 8
    _fields_ = [
        ("hostType", c_char_p),
        ("metadataSize", c_uint32),
        ("metadata", POINTER(c_uint8)),
    ]


class _NativeHostInfo(ctypes.Structure):
    _pack_ = 8
    _fields_ = [
        ("hostPort", c_int32),
        ("processId", c_uint32),
        ("envelopeProtoVersion", c_uint32),
        ("hostType", c_char_p),
        ("metadataSize", c_uint32),
        ("metadata", POINTER(c_uint8)),
    ]


class _NativeClientInfo(ctypes.Structure):
    _pack_ = 8
    _fields_ = [
        ("clientId", c_uint32),
        ("processId", c_uint32),
        ("envelopeProtoVersion", c_uint32),
        ("metadataSize", c_uint32),
        ("metadata", POINTER(c_uint8)),
    ]


class _NativeCallbacks(ctypes.Structure):
    _pack_ = 8
    _fields_ = [
        ("size", c_uint32),
        ("userData", c_void_p),
        ("onOpen", c_void_p),
        ("onClose", c_void_p),
        ("onTask", c_void_p),
        ("onStream", c_void_p),
        ("onEvent", c_void_p),
        ("onCancel", c_void_p),
        ("onReply", c_void_p),
        ("onDispose", c_void_p),
    ]


CLIENT_CALLBACK = CFUNCTYPE(None, c_void_p, c_uint32)
TASK_CALLBACK = CFUNCTYPE(None, c_void_p, c_uint32, POINTER(_NativeEnvelope))
DISPOSE_CALLBACK = CFUNCTYPE(None, c_void_p)
WAKEUP_CALLBACK = CFUNCTYPE(None, c_void_p)


class RuntimeSdkError(RuntimeError):
    """Runtime 动态库加载或 ABI 校验失败异常。"""
    pass


def _unload_library(library):
    """跨平台卸载 ctypes 已加载的动态库句柄。"""
    import _ctypes
    if hasattr(_ctypes, "dlclose"):
        _ctypes.dlclose(library._handle)
    else:
        _ctypes.FreeLibrary(library._handle)


def _coerce_bytes(value):
    """将 bytes / bytearray / memoryview / str 统一转换为 bytes（None 返回 None）。"""
    if value is None:
        return None
    if isinstance(value, str):
        return value.encode("utf-8")
    return bytes(value)


class RuntimeHost:
    """RapidLink Runtime 宿主侧 Python 封装（与 C++ / TypeScript / C# RuntimeHost 一一对应）。"""

    # 同一模块只有一个运行时。原生层只持有函数指针，必须保留包装实例直到显式销毁或注销。
    _owners = {}
    _live_listeners = {}

    def __init__(self, path):
        """按绝对路径加载 Runtime 动态库，绑定 C ABI 导出符号并校验 ABI 版本。"""
        if not path:
            raise ValueError("path must be an absolute library path")
        self._lib = ctypes.CDLL(path)
        self._initialized = False
        self._owner_thread = None
        self._callback_state = threading.local()
        self._listener_refs = None
        self._async_callback_ref = None
        self._wakeup_trampoline_ref = None
        self._wakeup_cb = None
        self._listeners = {}
        self._listener_ids = {}
        self._async_registrations = {}
        self._next_registration = 1
        try:
            lib = self._lib
            signatures = {
                "runtime_abi_version": (c_uint32, []),
                "runtime_envelope_version": (c_uint32, []),
                "runtime_init": (c_uint8, [POINTER(_NativeInitOptions)]),
                "runtime_init_external": (c_uint8, [POINTER(_NativeInitOptions), c_void_p, c_void_p]),
                "runtime_destroy": (None, []),
                "runtime_poll": (c_uint8, []),
                "runtime_is_in_sync_wait": (c_uint8, []),
                "runtime_host_info": (c_uint8, [POINTER(POINTER(_NativeHostInfo))]),
                "runtime_list_hosts": (c_uint8, [POINTER(POINTER(_NativeHostInfo)), POINTER(c_uint32)]),
                "runtime_client_info": (c_uint8, [c_uint32, POINTER(POINTER(_NativeClientInfo))]),
                "runtime_list_clients": (c_uint8, [POINTER(POINTER(_NativeClientInfo)), POINTER(c_uint32)]),
                "runtime_close_client": (c_uint8, [c_uint32]),
                "runtime_on": (c_uint32, [POINTER(_NativeCallbacks)]),
                "runtime_off": (c_uint8, [c_uint32]),
                "runtime_event_count": (c_uint32, [c_uint32]),
                "runtime_event_envelopes": (c_uint8, [c_uint32, POINTER(POINTER(_NativeEventItem)), POINTER(c_uint32)]),
                "runtime_task": (c_uint64, [POINTER(_NativeTaskOptions)]),
                "runtime_async_task": (c_uint64, [POINTER(_NativeTaskOptions), POINTER(c_void_p), c_void_p]),
                "runtime_sync_task": (c_uint8, [POINTER(_NativeTaskOptions), POINTER(POINTER(_NativeEnvelope))]),
                "runtime_stream": (c_uint64, [POINTER(_NativeStreamOptions)]),
                "runtime_async_stream": (c_uint8, [POINTER(_NativeStreamOptions), POINTER(c_void_p), c_void_p]),
                "runtime_sync_stream": (c_uint8, [POINTER(_NativeStreamOptions), POINTER(POINTER(_NativeEnvelope))]),
                "runtime_reply": (c_uint8, [POINTER(_NativeReplyOptions)]),
                "runtime_reply_error": (c_uint8, [POINTER(_NativeReplyOptions)]),
                "runtime_cancel": (c_uint8, [POINTER(_NativeCancelOptions)]),
                "runtime_event": (c_uint8, [POINTER(_NativeEventOptions)]),
                "runtime_async_event": (c_uint8, [POINTER(_NativeEventOptions), POINTER(c_void_p), c_void_p]),
                "runtime_sync_event": (c_uint8, [POINTER(_NativeEventOptions), POINTER(POINTER(_NativeEnvelope))]),
                "runtime_free": (None, [c_void_p]),
            }
            for name, (result, args) in signatures.items():
                function = getattr(lib, name)
                function.restype, function.argtypes = result, args
            if lib.runtime_abi_version() != ABI_VERSION:
                raise RuntimeSdkError("Runtime ABI version mismatch")
        except (AttributeError, RuntimeSdkError):
            _unload_library(self._lib)
            self._lib = None
            raise

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()
        return False

    # 析构线程不可预测。通过 close 或 with 显式结束会话，避免从 GC 回调卸载活动模块。
    def _check_owner(self):
        if self._owner_thread is not None and self._owner_thread != threading.get_ident():
            raise RuntimeSdkError("Use the runtime initialization thread")

    def _start(self, init, *args):
        handle = self._lib._handle
        if self._owners.setdefault(handle, self) is not self:
            return False
        try:
            if not init(*args):
                return False
            self._initialized = True
            self._owner_thread = threading.get_ident()
            return True
        finally:
            if not self._initialized:
                self._owners.pop(handle, None)

    # 分线程维护回调深度，让 close 能识别重入，异常退出也要恢复上一层计数。
    def _invoke_callback(self, callback, *args):
        depth = getattr(self._callback_state, "depth", 0)
        self._callback_state.depth = depth + 1
        try:
            callback(*args)
        finally:
            self._callback_state.depth = depth

    def _ensure_wakeup_trampoline(self):
        """绑定到实例生命周期的单一 C 唤醒跳板，杜绝重复 init 时旧 CFUNCTYPE 被 GC 导致悬空指针崩溃。"""
        if self._wakeup_trampoline_ref is None:
            # 原生层保留同一函数地址，每次调用时读取当前安装的唤醒回调。
            def _trampoline(_ud):
                cb = self._wakeup_cb
                if cb is not None:
                    try:
                        self._invoke_callback(cb)
                    except Exception:
                        pass
            self._wakeup_trampoline_ref = WAKEUP_CALLBACK(_trampoline)
        return self._wakeup_trampoline_ref

    @staticmethod
    def _build_native_init_options(options):
        """校验并将 Python InitOptions 转换为 ctypes _NativeInitOptions（持有底层缓冲引用防 GC）。"""
        if options is None:
            return None, None, None
        if not isinstance(options, InitOptions):
            raise TypeError("expected InitOptions")

        host_type_bytes = _coerce_bytes(options.host_type) if options.host_type else None
        raw_metadata = _coerce_bytes(options.metadata)
        metadata_buf = None
        metadata_ptr = None
        metadata_size = 0
        if raw_metadata:
            metadata_size = len(raw_metadata)
            metadata_buf = (c_uint8 * metadata_size).from_buffer_copy(raw_metadata)
            metadata_ptr = ctypes.cast(metadata_buf, POINTER(c_uint8))

        native = _NativeInitOptions(
            hostType=host_type_bytes,
            metadataSize=metadata_size,
            metadata=metadata_ptr,
        )
        return native, host_type_bytes, metadata_buf

    def init(self, options=None):
        """启动运行时服务（接入平台原生主循环：Windows HWND_MESSAGE / macOS CFRunLoop）。"""
        self._check_owner()
        native, _ht, _hd = self._build_native_init_options(options)
        opts_arg = ctypes.byref(native) if native is not None else None
        return self._start(self._lib.runtime_init, opts_arg)

    def init_external(self, options=None, on_wakeup=None):
        """以【外部主循环托管模式】启动运行时服务（由宿主主线程调用 poll() 排空）。"""
        self._check_owner()
        native, _ht, _hd = self._build_native_init_options(options)
        prev_wakeup_cb = self._wakeup_cb
        wakeup_ptr = None
        if on_wakeup is not None:
            if not callable(on_wakeup):
                raise TypeError("on_wakeup must be callable")
            trampoline = self._ensure_wakeup_trampoline()
            self._wakeup_cb = on_wakeup
            wakeup_ptr = ctypes.cast(trampoline, c_void_p).value

        opts_arg = ctypes.byref(native) if native is not None else None
        ok = self._start(self._lib.runtime_init_external, opts_arg, wakeup_ptr, None)
        if not ok:
            self._wakeup_cb = prev_wakeup_cb
        return ok

    def poll(self):
        """【外部托管模式】在主线程非阻塞排空一次就绪消息，有活动返回 True。"""
        return self._initialized and self._lib.runtime_poll() != 0

    def is_in_sync_wait(self):
        """查询当前主线程是否正在执行 task_sync / stream_sync / event_sync 同步等待。"""
        return self._initialized and self._lib.runtime_is_in_sync_wait() != 0

    def destroy(self):
        """所有者结束会话，其他包装对象只注销自身监听。"""
        if self._lib is None:
            return
        self._check_owner()
        if not self._initialized:
            for listener_id in list(self._listener_ids.values()):
                self.off(listener_id)
            return
        self._lib.runtime_destroy()
        self._initialized = False
        self._owners.pop(self._lib._handle, None)
        self._wakeup_cb = None
        self._async_registrations.clear()

    def abi_version(self):
        """获取动态库导出的 C ABI 版本号。"""
        return self._lib.runtime_abi_version()

    def envelope_version(self):
        """获取动态库支持的 Envelope 协议版本号。"""
        return self._lib.runtime_envelope_version()

    @staticmethod
    def _host_info_from_native(item):
        raw_metadata = (
            ctypes.string_at(item.metadata, item.metadataSize)
            if item.metadataSize and item.metadata
            else b""
        )
        return HostInfo(
            host_port=int(item.hostPort),
            process_id=int(item.processId),
            envelope_proto_version=int(item.envelopeProtoVersion),
            host_type=item.hostType.decode("utf-8", errors="replace") if item.hostType else "",
            metadata=raw_metadata,
        )

    def host_info(self):
        """查询当前宿主的运行信息快照（未启动时返回 None）。"""
        if self._lib is None:
            return None
        info_ptr = POINTER(_NativeHostInfo)()
        ok = self._lib.runtime_host_info(ctypes.byref(info_ptr))
        if ok == 0 or not info_ptr:
            if info_ptr:
                self._lib.runtime_free(ctypes.cast(info_ptr, c_void_p))
            return None
        try:
            return self._host_info_from_native(info_ptr.contents)
        finally:
            self._lib.runtime_free(ctypes.cast(info_ptr, c_void_p))

    def list_hosts(self):
        """枚举本机所有在线宿主列表（含各宿主自定义元数据）。"""
        if self._lib is None:
            return []
        items_ptr = POINTER(_NativeHostInfo)()
        count = c_uint32(0)
        ok = self._lib.runtime_list_hosts(ctypes.byref(items_ptr), ctypes.byref(count))
        if ok == 0 or not items_ptr or count.value == 0:
            if items_ptr:
                self._lib.runtime_free(ctypes.cast(items_ptr, c_void_p))
            return []
        try:
            return [self._host_info_from_native(items_ptr[i]) for i in range(count.value)]
        finally:
            self._lib.runtime_free(ctypes.cast(items_ptr, c_void_p))

    @staticmethod
    def _client_info_from_native(item):
        raw_metadata = (
            ctypes.string_at(item.metadata, item.metadataSize)
            if item.metadataSize and item.metadata
            else b""
        )
        return ClientInfo(
            client_id=int(item.clientId),
            process_id=int(item.processId),
            envelope_proto_version=int(item.envelopeProtoVersion),
            metadata=raw_metadata,
        )

    def client_info(self, client_id):
        """查询指定客户端的身份快照（on_open 与 on_close 回调内均有效）。"""
        if self._lib is None or not client_id:
            return None
        info_ptr = POINTER(_NativeClientInfo)()
        ok = self._lib.runtime_client_info(int(client_id), ctypes.byref(info_ptr))
        if ok == 0 or not info_ptr:
            if info_ptr:
                self._lib.runtime_free(ctypes.cast(info_ptr, c_void_p))
            return None
        try:
            return self._client_info_from_native(info_ptr.contents)
        finally:
            self._lib.runtime_free(ctypes.cast(info_ptr, c_void_p))

    def list_clients(self):
        """枚举当前所有在线已握手客户端身份列表。"""
        if self._lib is None:
            return []
        items_ptr = POINTER(_NativeClientInfo)()
        count = c_uint32(0)
        ok = self._lib.runtime_list_clients(ctypes.byref(items_ptr), ctypes.byref(count))
        if ok == 0 or not items_ptr or count.value == 0:
            if items_ptr:
                self._lib.runtime_free(ctypes.cast(items_ptr, c_void_p))
            return []
        try:
            return [self._client_info_from_native(items_ptr[i]) for i in range(count.value)]
        finally:
            self._lib.runtime_free(ctypes.cast(items_ptr, c_void_p))

    def _ensure_listener_refs(self):
        """延迟初始化并持有 C 监听回调跳板引用，防止被 Python GC 回收。"""
        if self._listener_refs is None:
            def make_client_cb(attr):
                def wrapper(token, client_id):
                    try:
                        cbs = self._listeners.get(token)
                        fn = getattr(cbs, attr, None) if cbs is not None else None
                        if fn is not None:
                            self._invoke_callback(fn, client_id)
                    except Exception:
                        pass
                return CLIENT_CALLBACK(wrapper)

            # 只有请求、流和事件可以要求回复，取消与回复通知中的异常不得产生新的回包。
            def make_env_cb(attr):
                auto_error = attr in ("on_task", "on_stream", "on_event")

                def wrapper(token, client_id, pointer):
                    env = None
                    try:
                        cbs = self._listeners.get(token)
                        fn = getattr(cbs, attr, None) if cbs is not None else None
                        if fn is not None and pointer:
                            env = self._envelope_from_native(pointer.contents)
                            self._invoke_callback(fn, client_id, env)
                    except Exception as exc:
                        if (
                            auto_error
                            and env is not None
                            and (env.ctrl & int(EnvelopeCtrl.EXPECT_REPLY)) != 0
                            and env.id != 0
                        ):
                            try:
                                err_bytes = str(exc).encode("utf-8", errors="replace")
                                self.reply_error(ReplyOptions(client_id=client_id, task_id=env.id, seq=env.seq, payload=err_bytes))
                            except Exception:
                                pass
                return TASK_CALLBACK(wrapper)

            # 等待原生层释放最后一个监听快照再删除 Python 引用，允许在回调内移除监听。
            def on_dispose(token):
                try:
                    self._listeners.pop(token, None)
                    self._listener_ids.pop(token, None)
                    self._live_listeners.pop((id(self), token), None)
                except Exception:
                    pass

            self._listener_refs = {
                "on_open": make_client_cb("on_open"),
                "on_close": make_client_cb("on_close"),
                "on_task": make_env_cb("on_task"),
                "on_stream": make_env_cb("on_stream"),
                "on_event": make_env_cb("on_event"),
                "on_cancel": make_env_cb("on_cancel"),
                "on_reply": make_env_cb("on_reply"),
                "on_dispose": DISPOSE_CALLBACK(on_dispose),
            }
        return self._listener_refs

    def on(self, callbacks):
        """注册监听回调表，成功返回非零监听 ID，未提供任何回调返回 0。"""
        if not isinstance(callbacks, RuntimeCallbacks):
            raise TypeError("expected RuntimeCallbacks")
        if (
            callbacks.on_open is None
            and callbacks.on_close is None
            and callbacks.on_task is None
            and callbacks.on_stream is None
            and callbacks.on_event is None
            and callbacks.on_cancel is None
            and callbacks.on_reply is None
        ):
            return 0
        refs = self._ensure_listener_refs()
        token = self._next_registration
        self._next_registration += 1
        self._listeners[token] = callbacks
        native = _NativeCallbacks()
        native.size = ctypes.sizeof(_NativeCallbacks)
        native.userData = c_void_p(token)
        if callbacks.on_open is not None:
            native.onOpen = ctypes.cast(refs["on_open"], c_void_p)
        if callbacks.on_close is not None:
            native.onClose = ctypes.cast(refs["on_close"], c_void_p)
        if callbacks.on_task is not None:
            native.onTask = ctypes.cast(refs["on_task"], c_void_p)
        if callbacks.on_stream is not None:
            native.onStream = ctypes.cast(refs["on_stream"], c_void_p)
        if callbacks.on_event is not None:
            native.onEvent = ctypes.cast(refs["on_event"], c_void_p)
        if callbacks.on_cancel is not None:
            native.onCancel = ctypes.cast(refs["on_cancel"], c_void_p)
        if callbacks.on_reply is not None:
            native.onReply = ctypes.cast(refs["on_reply"], c_void_p)
        native.onDispose = ctypes.cast(refs["on_dispose"], c_void_p)
        listener_id = self._lib.runtime_on(ctypes.byref(native))
        if listener_id == 0:
            self._listeners.pop(token, None)
        else:
            self._listener_ids[token] = listener_id
            self._live_listeners[(id(self), token)] = self
        return listener_id

    def off(self, listener_id):
        """按监听 ID 注销已注册的监听回调。"""
        if not listener_id:
            return False
        return self._lib.runtime_off(listener_id) != 0

    def on_open(self, listener):
        """监听客户端连接打开。"""
        return 0 if not callable(listener) else self.on(RuntimeCallbacks(on_open=listener))

    def on_close(self, listener):
        """监听客户端连接断开。"""
        return 0 if not callable(listener) else self.on(RuntimeCallbacks(on_close=listener))

    def on_task(self, listener):
        """监听客户端发来的普通任务请求。"""
        return 0 if not callable(listener) else self.on(RuntimeCallbacks(on_task=listener))

    def on_stream(self, listener):
        """监听客户端发来的流式消息帧。"""
        return 0 if not callable(listener) else self.on(RuntimeCallbacks(on_stream=listener))

    def on_event(self, listener):
        """监听客户端事件。按位检查 ctrl，OPEN 表示订阅或更新，END 表示退订或断连，其余为触发。"""
        return 0 if not callable(listener) else self.on(RuntimeCallbacks(on_event=listener))

    def on_cancel(self, listener):
        """监听未被消费的取消帧。"""
        return 0 if not callable(listener) else self.on(RuntimeCallbacks(on_cancel=listener))

    def on_reply(self, listener):
        """监听未指定专属回调的兜底回复。"""
        return 0 if not callable(listener) else self.on(RuntimeCallbacks(on_reply=listener))

    @staticmethod
    def _envelope_from_native(view):
        """将 C 层 _NativeEnvelope 视图深拷贝转换为 Python Envelope 对象。"""
        payload = ctypes.string_at(view.payload, view.payloadLen) if view.payloadLen and view.payload else b""
        return Envelope(
            id=view.id, type=view.type, ctrl=view.ctrl, seq=view.seq,
            flag=view.flag, payload=payload
        )

    def _ensure_async_callback(self):
        """延迟初始化单次异步回复共享 C 回调跳板（触发后自动移除 token 注册项）。"""
        if self._async_callback_ref is None:
            def wrapper(token, client_id, pointer):
                try:
                    # 先取走一次性登记项，回调中重入或关闭时不会再次投递该结果。
                    entry = self._async_registrations.pop(token, None)
                    if entry is None:
                        return
                    envelope = self._envelope_from_native(pointer.contents) if pointer else None
                    self._invoke_callback(entry, client_id, envelope)
                except Exception:
                    pass
            self._async_callback_ref = TASK_CALLBACK(wrapper)
        return self._async_callback_ref

    def _register_async_callback(self, callback):
        """登记单次异步 Python 回调并返回 (token, C 函数指针, userData)。"""
        if callback is None:
            return None, None, None
        if not callable(callback):
            raise TypeError("callback must be callable")
        cb_ref = self._ensure_async_callback()
        token = self._next_registration
        self._next_registration += 1
        self._async_registrations[token] = callback
        native_callback = ctypes.cast(cb_ref, c_void_p)
        return token, native_callback, c_void_p(token)

    def task(self, options):
        """发送单向普通任务请求（不等待回复），成功返回任务 ID，失败返回 0。"""
        if not isinstance(options, TaskOptions):
            raise TypeError("expected TaskOptions")
        if not self._initialized:
            return 0
        buf = (c_uint8 * len(options.payload)).from_buffer_copy(options.payload) if options.payload else None
        pointer = ctypes.cast(buf, POINTER(c_uint8)) if buf is not None else None
        native = _NativeTaskOptions(options.client_id, options.flag, len(options.payload), pointer)
        return self._lib.runtime_task(ctypes.byref(native))

    def close_client(self, client_id):
        """主动断开指定客户端连接并触发内部清理与 onClose 通知。"""
        if not self._initialized or not client_id:
            return False
        return self._lib.runtime_close_client(int(client_id)) != 0

    def task_async(self, options, callback=None):
        """异步发送普通任务请求，通过 callback 接收回复；成功返回非零任务 ID，失败返回 0。"""
        if not isinstance(options, TaskOptions):
            raise TypeError("expected TaskOptions")
        if not self._initialized:
            return 0
        buf = (c_uint8 * len(options.payload)).from_buffer_copy(options.payload) if options.payload else None
        pointer = ctypes.cast(buf, POINTER(c_uint8)) if buf is not None else None
        native = _NativeTaskOptions(options.client_id, options.flag, len(options.payload), pointer)
        token, native_callback, user_data = self._register_async_callback(callback)
        cb_arg = ctypes.byref(native_callback) if native_callback is not None else None
        task_id = int(self._lib.runtime_async_task(ctypes.byref(native), cb_arg, user_data))
        if task_id == 0 and token is not None:
            self._async_registrations.pop(token, None)
        return task_id

    def task_sync(self, options):
        """同步阻塞发送普通任务请求并等待回复（仅主线程调用，自动释放底层回复内存）。"""
        if not isinstance(options, TaskOptions):
            raise TypeError("expected TaskOptions")
        if not self._initialized:
            return None
        buf = (c_uint8 * len(options.payload)).from_buffer_copy(options.payload) if options.payload else None
        pointer = ctypes.cast(buf, POINTER(c_uint8)) if buf is not None else None
        native = _NativeTaskOptions(options.client_id, options.flag, len(options.payload), pointer)
        reply_ptr = POINTER(_NativeEnvelope)()
        try:
            ok = self._lib.runtime_sync_task(ctypes.byref(native), ctypes.byref(reply_ptr))
            if ok == 0 or not reply_ptr:
                return None
            return self._envelope_from_native(reply_ptr.contents)
        finally:
            if reply_ptr:
                self._lib.runtime_free(ctypes.cast(reply_ptr, c_void_p))

    def stream(self, options):
        """发送单向流式消息帧（不等待回复），成功返回流 ID，失败返回 0。"""
        if not isinstance(options, StreamOptions):
            raise TypeError("expected StreamOptions")
        if not self._initialized:
            return 0
        buf = (c_uint8 * len(options.payload)).from_buffer_copy(options.payload) if options.payload else None
        pointer = ctypes.cast(buf, POINTER(c_uint8)) if buf is not None else None
        native = _NativeStreamOptions(
            options.client_id, options.task_id, options.flag,
            int(options.stream_type), len(options.payload), pointer
        )
        return self._lib.runtime_stream(ctypes.byref(native))

    def stream_async(self, options, callback=None):
        """异步发送流式消息帧，通过 callback 接收该帧回复。"""
        if not isinstance(options, StreamOptions):
            raise TypeError("expected StreamOptions")
        if not self._initialized:
            return False
        buf = (c_uint8 * len(options.payload)).from_buffer_copy(options.payload) if options.payload else None
        pointer = ctypes.cast(buf, POINTER(c_uint8)) if buf is not None else None
        native = _NativeStreamOptions(
            options.client_id, options.task_id, options.flag,
            int(options.stream_type), len(options.payload), pointer
        )
        token, native_callback, user_data = self._register_async_callback(callback)
        cb_arg = ctypes.byref(native_callback) if native_callback is not None else None
        ok = self._lib.runtime_async_stream(ctypes.byref(native), cb_arg, user_data) != 0
        if not ok and token is not None:
            self._async_registrations.pop(token, None)
        return ok

    def stream_sync(self, options):
        """同步阻塞发送流式消息帧并等待回复（仅主线程调用，自动释放底层回复内存）。"""
        if not isinstance(options, StreamOptions):
            raise TypeError("expected StreamOptions")
        if not self._initialized:
            return None
        buf = (c_uint8 * len(options.payload)).from_buffer_copy(options.payload) if options.payload else None
        pointer = ctypes.cast(buf, POINTER(c_uint8)) if buf is not None else None
        native = _NativeStreamOptions(
            options.client_id, options.task_id, options.flag,
            int(options.stream_type), len(options.payload), pointer
        )
        reply_ptr = POINTER(_NativeEnvelope)()
        try:
            ok = self._lib.runtime_sync_stream(ctypes.byref(native), ctypes.byref(reply_ptr))
            if ok == 0 or not reply_ptr:
                return None
            return self._envelope_from_native(reply_ptr.contents)
        finally:
            if reply_ptr:
                self._lib.runtime_free(ctypes.cast(reply_ptr, c_void_p))

    def reply(self, options):
        """向指定客户端发送任务、流或事件的回复帧。"""
        if not isinstance(options, ReplyOptions):
            raise TypeError("expected ReplyOptions")
        if not self._initialized:
            return False
        buf = (c_uint8 * len(options.payload)).from_buffer_copy(options.payload) if options.payload else None
        pointer = ctypes.cast(buf, POINTER(c_uint8)) if buf is not None else None
        native = _NativeReplyOptions(options.client_id, options.task_id, options.seq, len(options.payload), pointer)
        return self._lib.runtime_reply(ctypes.byref(native)) != 0

    def reply_error(self, options):
        """以 ERROR 控制位向指定客户端发送任务、流或事件的错误回复帧。"""
        if not isinstance(options, ReplyOptions):
            raise TypeError("expected ReplyOptions")
        if not self._initialized:
            return False
        buf = (c_uint8 * len(options.payload)).from_buffer_copy(options.payload) if options.payload else None
        pointer = ctypes.cast(buf, POINTER(c_uint8)) if buf is not None else None
        native = _NativeReplyOptions(options.client_id, options.task_id, options.seq, len(options.payload), pointer)
        return self._lib.runtime_reply_error(ctypes.byref(native)) != 0

    def cancel(self, options):
        """向指定客户端发送任务或流的取消帧。"""
        if not isinstance(options, CancelOptions):
            raise TypeError("expected CancelOptions")
        if not self._initialized:
            return False
        buf = (c_uint8 * len(options.payload)).from_buffer_copy(options.payload) if options.payload else None
        pointer = ctypes.cast(buf, POINTER(c_uint8)) if buf is not None else None
        native = _NativeCancelOptions(options.client_id, options.task_id, options.seq, len(options.payload), pointer)
        return self._lib.runtime_cancel(ctypes.byref(native)) != 0

    def event_count(self, flag=0):
        """查询指定 flag 事件的当前活跃订阅数（flag=0 返回全部事件总数）。"""
        return self._lib.runtime_event_count(flag) if self._initialized else 0

    def event_envelopes(self, flag=0):
        """查询指定 flag 的全部活跃事件订阅快照列表（flag=0 返回全部订阅）。"""
        if not self._initialized:
            return []
        items_ptr = POINTER(_NativeEventItem)()
        count = c_uint32(0)
        ok = self._lib.runtime_event_envelopes(flag, ctypes.byref(items_ptr), ctypes.byref(count))
        if ok == 0:
            return []
        try:
            out = []
            for i in range(count.value):
                native_item = items_ptr[i]
                payload = (
                    ctypes.string_at(native_item.payload, native_item.payloadLen)
                    if native_item.payloadLen and bool(native_item.payload)
                    else b""
                )
                out.append(
                    EventItem(
                        client_id=native_item.clientId,
                        id=native_item.id,
                        type=native_item.type,
                        ctrl=native_item.ctrl,
                        flag=native_item.flag,
                        payload=payload,
                        seq=native_item.seq,
                    )
                )
            return out
        finally:
            if items_ptr:
                self._lib.runtime_free(ctypes.cast(items_ptr, c_void_p))

    def event(self, options):
        """单向触发指定事件订阅（不等待回复）。"""
        if not isinstance(options, EventOptions):
            raise TypeError("expected EventOptions")
        if not self._initialized:
            return False
        buf = (c_uint8 * len(options.payload)).from_buffer_copy(options.payload) if options.payload else None
        pointer = ctypes.cast(buf, POINTER(c_uint8)) if buf is not None else None
        native = _NativeEventOptions(options.client_id, options.event_id, len(options.payload), pointer)
        return self._lib.runtime_event(ctypes.byref(native)) != 0

    def event_async(self, options, callback=None):
        """异步触发指定事件订阅，通过 callback 接收回复。"""
        if not isinstance(options, EventOptions):
            raise TypeError("expected EventOptions")
        if not self._initialized:
            return False
        buf = (c_uint8 * len(options.payload)).from_buffer_copy(options.payload) if options.payload else None
        pointer = ctypes.cast(buf, POINTER(c_uint8)) if buf is not None else None
        native = _NativeEventOptions(options.client_id, options.event_id, len(options.payload), pointer)
        token, native_callback, user_data = self._register_async_callback(callback)
        cb_arg = ctypes.byref(native_callback) if native_callback is not None else None
        ok = self._lib.runtime_async_event(ctypes.byref(native), cb_arg, user_data) != 0
        if not ok and token is not None:
            self._async_registrations.pop(token, None)
        return ok

    def event_sync(self, options):
        """同步触发指定事件订阅并在主线程阻塞等待回复（自动释放底层回复内存）。"""
        if not isinstance(options, EventOptions):
            raise TypeError("expected EventOptions")
        if not self._initialized:
            return None
        buf = (c_uint8 * len(options.payload)).from_buffer_copy(options.payload) if options.payload else None
        pointer = ctypes.cast(buf, POINTER(c_uint8)) if buf is not None else None
        native = _NativeEventOptions(options.client_id, options.event_id, len(options.payload), pointer)
        reply_ptr = POINTER(_NativeEnvelope)()
        try:
            ok = self._lib.runtime_sync_event(ctypes.byref(native), ctypes.byref(reply_ptr))
            if ok == 0 or not reply_ptr:
                return None
            return self._envelope_from_native(reply_ptr.contents)
        finally:
            if reply_ptr:
                self._lib.runtime_free(ctypes.cast(reply_ptr, c_void_p))

    def close(self):
        """销毁运行时服务并卸载动态库句柄。"""
        if self._lib is None:
            return
        self._check_owner()
        if getattr(self._callback_state, "depth", 0) or self.is_in_sync_wait():
            raise RuntimeSdkError("Close after all callbacks and runtime calls have returned")
        self.destroy()
        self._wakeup_trampoline_ref = None
        if self._listener_ids:
            raise RuntimeSdkError("Close after pending listener callbacks have returned")
        self._listener_refs = None
        self._async_callback_ref = None
        _unload_library(self._lib)
        self._lib = None


def runtime_host_open(path):
    """按绝对路径打开并返回 RuntimeHost 实例。"""
    return RuntimeHost(path)


def runtime_host_close(host):
    """关闭并卸载指定的 RuntimeHost 实例。"""
    if host is not None:
        host.close()
