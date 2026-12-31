"""RapidLink Client 原生绑定。由所属线程通过 poll 驱动回调。"""
import ctypes
import itertools
import sys
from ctypes import POINTER, c_uint8, c_uint32, c_uint64, c_void_p, c_char_p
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
        _NativeTaskOptions, _NativeEventOptions, CLIENT_CALLBACK,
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
    "envelope_header_size", "RuntimeClient", "ClientAdapter",
]


# C++ 为原始订阅分配奇数 ID，本地回调句柄使用偶数。
_next_handle = itertools.count(2, 2)


class ClientAdapter(RuntimeAdapter):
    """绑定一条到 Host 的连接，提供宿主查询和事件订阅。"""

    def host_info(self):
        return self.runtime.host_info(self.client_id)

    def subscribe(self, flag, payload=b"", handler=None):
        """按过滤字节复用订阅。有回调时返回本地句柄，否则返回原始事件 ID。"""
        if callable(payload) and handler is None:
            handler, payload = payload, b""
        if handler is not None and not callable(handler):
            raise TypeError("expected event handler")
        if not self.client_id:
            return 0
        self.runtime._check_owner()
        options = TaskOptions(self.client_id, flag, _coerce_bytes(payload) or b"")
        native = _NativeTaskOptions(options.client_id, flag, len(options.payload),
                                    ctypes.cast(options.payload, POINTER(c_uint8)))
        event_id = self.runtime._lib.runtime_subscribe(ctypes.byref(native))
        if not event_id or handler is None:
            return event_id
        if not self.runtime._subscription_listener:
            # 使用原始订阅的会话无需跨 ctypes 额外复制事件。
            self.runtime._subscription_listener = self.runtime.on_event(self.runtime._dispatch_subscription)
            if not self.runtime._subscription_listener:
                self.unsubscribe(event_id)
                return 0
        handle = next(_next_handle)
        # 注册和退订时替换元组，本次派发可安全地沿用原快照。
        listeners = self.runtime._subscriptions.setdefault(self.client_id, {})
        listeners[event_id] = listeners.get(event_id, ()) + ((handle, handler),)
        self.runtime._handles[handle] = (self.client_id, event_id)
        return handle

    def unsubscribe(self, event_id, payload=b""):
        """按句柄释放一次，传入回调释放本连接上该函数的所有登记。"""
        if not self.client_id or (not callable(event_id) and not event_id):
            return False
        self.runtime._check_owner()
        listeners = self.runtime._subscriptions.get(self.client_id, {})
        if callable(event_id):
            handles = [key for group in listeners.values() for key, fn in group if fn is event_id]
            removed = False
            for key in handles:
                if self.unsubscribe(key, payload):
                    removed = True
            return removed
        handle = None
        if event_id % 2 == 0:
            handle = event_id
            entry = self.runtime._handles.get(handle)
            if not entry or entry[0] != self.client_id:
                return False
            event_id = entry[1]
        options = EventOptions(self.client_id, event_id, payload)
        native = _NativeEventOptions(options.client_id, event_id, len(options.payload),
                                     ctypes.cast(options.payload, POINTER(c_uint8)))
        if not self.runtime._lib.runtime_unsubscribe(ctypes.byref(native)):
            return False
        if handle is not None:
            self.runtime._handles.pop(handle)
            remaining = tuple(item for item in listeners[event_id] if item[0] != handle)
            if remaining:
                listeners[event_id] = remaining
            else:
                del listeners[event_id]
            self.runtime._release_subscription_listener()
        return True


class RuntimeClient(RuntimeBase):
    _prefix = "rl_client_"
    _adapter_type = ClientAdapter
    _signatures = {
        "runtime_init_external": (c_uint8, [c_void_p, c_void_p]),
        "runtime_connect": (c_uint8, [c_uint32, c_char_p, c_uint32, CLIENT_CALLBACK, c_void_p]),
        "runtime_close": (c_uint8, [c_uint32]),
        "runtime_host_info": (c_uint8, [c_uint32, POINTER(POINTER(_NativeHostInfo))]),
        "runtime_subscribe": (c_uint64, [POINTER(_NativeTaskOptions)]),
        "runtime_unsubscribe": (c_uint8, [POINTER(_NativeEventOptions)]),
    }

    def init_external(self, on_wakeup=None):
        """唤醒回调可能在后台线程运行，只负责通知初始化线程调用 poll。"""
        self._check_owner()
        if self._initialized:
            return False
        if on_wakeup is not None and not callable(on_wakeup):
            raise TypeError("expected wakeup callback")
        self._wakeup_cb = on_wakeup
        wake = self._ensure_wakeup_trampoline() if on_wakeup else None
        # 一次初始化只创建一个 C 函数指针，并在整个会话中持有它。
        self._connected = CLIENT_CALLBACK(self._finish_connect)
        self._subscriptions = {}
        self._handles = {}
        self._subscription_listener = 0
        return self._start(self._lib.runtime_init_external, wake, None)

    def _release_subscription_listener(self):
        if not self._handles and self._subscription_listener and self.off(self._subscription_listener):
            self._subscription_listener = 0

    def _detach(self, client_id):
        for group in self._subscriptions.pop(client_id, {}).values():
            for handle, _ in group:
                self._handles.pop(handle, None)
        self._release_subscription_listener()
        super()._detach(client_id)

    def destroy(self):
        super().destroy()
        self._subscriptions = {}
        self._handles = {}

    def _dispatch_subscription(self, client_id, message):
        groups = self._subscriptions.get(client_id)
        listeners = groups and groups.get(message.id)
        if not listeners:
            # 保留原生层未登记事件处理器时的错误回执。
            if message.ctrl & EnvelopeCtrl.EXPECT_REPLY and not any(
                cb.on_event and cb.on_event != self._dispatch_subscription for cb in self._listeners.values()
            ):
                self.reply_error(ReplyOptions(client_id, message.id, b"No handler registered", message.seq))
            return
        result = b""
        if message.ctrl & EnvelopeCtrl.END:
            del groups[message.id]
            for handle, _ in listeners:
                del self._handles[handle]
            self._release_subscription_listener()
        else:
            for _, callback in listeners:
                try:
                    value = callback(message)
                    if isinstance(value, (bytes, bytearray, memoryview)):
                        result = bytes(value)
                except Exception as exc:
                    self._report_callback_error(exc)
        if message.ctrl & EnvelopeCtrl.EXPECT_REPLY:
            self.reply(ReplyOptions(client_id, message.id, result, message.seq))

    def _finish_connect(self, token, client_id):
        callback = self._async_registrations.pop(token, None)
        if callback:
            try:
                self._attach(client_id)
                self._invoke_callback(callback, self.adapter(client_id))
            except Exception as exc:
                self._report_callback_error(exc)

    def connect(self, port, callback, metadata=b""):
        """返回 False 时不回调。受理后回调一次，握手成功传入 ClientAdapter，失败或销毁传入 None。"""
        self._check_owner()
        if not self._initialized or not callable(callback) or not 1 <= port <= 65535:
            return False
        data = _coerce_bytes(metadata) or b""
        if len(data) > 256 * 1024:
            return False
        token = self._register_callback(self._async_registrations, callback)
        if not self._lib.runtime_connect(port, data, len(data), self._connected, token):
            self._async_registrations.pop(token, None)
            return False
        return True

    def close_client(self, client_id):
        return bool(self._initialized and self._lib.runtime_close(client_id))

    def host_info(self, client_id):
        info = POINTER(_NativeHostInfo)()
        if not self._initialized or not self._lib.runtime_host_info(client_id, ctypes.byref(info)):
            return None
        try:
            return self._host_info_from_native(info.contents)
        finally:
            self._lib.runtime_free(info)
