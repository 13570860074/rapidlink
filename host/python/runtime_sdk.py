"""RapidLink Host 的 ctypes 绑定。收发消息和回调分派由 RuntimeBase 实现。"""
import ctypes
import sys
from ctypes import POINTER, c_uint8, c_uint32, c_void_p
from pathlib import Path

# 安装时共享模块在同一目录，源码树中从 common/dispatch 加载。
_source = Path(__file__).resolve().parent.parent.parent / "common" / "dispatch"
_in_tree = not Path(__file__).with_name("_rapidlink_runtime.py").exists()
if _in_tree:
    sys.path.insert(0, str(_source))
try:
    from _rapidlink_runtime import (
        ABI_VERSION, ENVELOPE_VERSION, MESSAGE_CANCEL, MESSAGE_EVENT, MESSAGE_REQUEST,
        MESSAGE_RESPONSE, MESSAGE_STREAM, CancelOptions, ClientInfo, Envelope, EnvelopeCtrl,
        EventItem, EventOptions, HostInfo, InitOptions, MessageType, ReplyOptions, RuntimeAdapter,
        RuntimeBase, RuntimeCallbacks, RuntimeSdkError, StreamOptions, StreamType, TaskOptions,
        envelope_header_size, _NativeHostInfo, _coerce_bytes,
        _NativeInitOptions, _NativeClientInfo, _NativeEventItem,
    )
finally:
    if _in_tree:
        sys.path.remove(str(_source))

# 两端显式导出同一组业务类型，避免把 ctypes、路径工具和原生回调指针暴露给通配导入。
__all__ = [
    "ABI_VERSION", "ENVELOPE_VERSION", "MESSAGE_CANCEL", "MESSAGE_EVENT", "MESSAGE_REQUEST",
    "MESSAGE_RESPONSE", "MESSAGE_STREAM", "CancelOptions", "ClientInfo", "Envelope", "EnvelopeCtrl",
    "EventItem", "EventOptions", "HostInfo", "InitOptions", "MessageType", "ReplyOptions", "RuntimeAdapter",
    "RuntimeBase", "RuntimeCallbacks", "RuntimeSdkError", "StreamOptions", "StreamType", "TaskOptions",
    "envelope_header_size", "RuntimeHost", "runtime_host_open", "runtime_host_close",
]


class RuntimeHost(RuntimeBase):
    _adapter_type = RuntimeAdapter
    _signatures = {
        "runtime_init": (c_uint8, [POINTER(_NativeInitOptions)]),
        "runtime_init_external": (c_uint8, [POINTER(_NativeInitOptions), c_void_p, c_void_p]),
        "runtime_host_info": (c_uint8, [POINTER(POINTER(_NativeHostInfo))]),
        "runtime_client_info": (c_uint8, [c_uint32, POINTER(POINTER(_NativeClientInfo))]),
        "runtime_list_clients": (c_uint8, [POINTER(POINTER(_NativeClientInfo)), POINTER(c_uint32)]),
        "runtime_close_client": (c_uint8, [c_uint32]),
        "runtime_event_count": (c_uint32, [c_uint32]),
        "runtime_event_envelopes": (c_uint8, [c_uint32, POINTER(POINTER(_NativeEventItem)), POINTER(c_uint32)]),
    }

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

    def close_client(self, client_id):
        """主动断开指定客户端连接并触发内部清理与 onClose 通知。"""
        if not self._initialized or not client_id:
            return False
        return self._lib.runtime_close_client(int(client_id)) != 0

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


def runtime_host_open(path):
    """按绝对路径打开并返回 RuntimeHost 实例。"""
    return RuntimeHost(path)


def runtime_host_close(host):
    """关闭并卸载指定的 RuntimeHost 实例。"""
    if host is not None:
        host.close()
