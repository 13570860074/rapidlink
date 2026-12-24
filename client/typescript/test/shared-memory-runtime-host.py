"""面向原生传输层集成测试的无 CAD 依赖 Windows Runtime 宿主进程。

在当前主线程初始化 Runtime 并泵送 Win32 派发消息，模拟 CAD 应用 UI 主线程行为；
业务载荷均为不透明原始字节，不依赖任何生成的业务层协议。
"""
import ctypes
import json
import os
from pathlib import Path
import queue
import socket
import sys
import threading
import time
from ctypes import wintypes


ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "runtime" / "host" / "python"))
from runtime_sdk import CallbackOptions, ReplyOptions, TaskOptions, WaitMode, runtime_sdk_open


ECHO = 0x7F001001
EVENT_THEN_REPLY = 0x7F001002
EVENT = 0x7F001003
UNRELATED_REPLY_FIRST = 0x7F001004
DROP_REPLY = 0x7F001005
REGISTER_OBSERVERS = 0x7F001006
OBSERVE_MESSAGE = 0x7F001007
READ_OBSERVATIONS = 0x7F001008
commands = queue.Queue()
main_thread = threading.get_ident()
callback_errors = []


def emit(value):
    """向标准输出打印一行 JSON 事件供父测试进程读取。"""
    print(json.dumps(value), flush=True)


def listening_ports():
    """扫描 12500..12529 端口段中当前已处于监听状态的端口集合。"""
    found = set()
    for port in range(12500, 12530):
        with socket.socket() as probe:
            probe.settimeout(0.01)
            if probe.connect_ex(("127.0.0.1", port)) == 0:
                found.add(port)
    return found


def read_commands():
    """后台线程：从标准输入逐行读取 JSON 控制指令并推入队列。"""
    for line in sys.stdin:
        try:
            commands.put(json.loads(line))
        except ValueError as error:
            commands.put({"command": "invalid", "error": str(error)})
    commands.put({"command": "stop"})


def main():
    """启动测试宿主、等待监听端口就绪并在主循环中处理命令与 Win32 消息泵。"""
    if sys.platform != "win32":
        raise RuntimeError("This test host requires the Windows UI message pump")
    if len(sys.argv) != 2:
        raise RuntimeError("Pass the path to the freshly built Runtime DLL")

    before = listening_ports()
    sdk = runtime_sdk_open(str(Path(sys.argv[1]).resolve()))
    user32 = ctypes.WinDLL("user32", use_last_error=True)
    user32.PeekMessageW.argtypes = [ctypes.POINTER(wintypes.MSG), wintypes.HWND,
                                   wintypes.UINT, wintypes.UINT, wintypes.UINT]
    user32.PeekMessageW.restype = wintypes.BOOL
    user32.TranslateMessage.argtypes = [ctypes.POINTER(wintypes.MSG)]
    user32.DispatchMessageW.argtypes = [ctypes.POINTER(wintypes.MSG)]
    user32.DispatchMessageW.restype = ctypes.c_ssize_t
    message = wintypes.MSG()

    def pump():
        while user32.PeekMessageW(ctypes.byref(message), None, 0, 0, 1):
            user32.TranslateMessage(ctypes.byref(message))
            user32.DispatchMessageW(ctypes.byref(message))

    observations = []

    def observe(received, context):
        if received.envelope.flag in (REGISTER_OBSERVERS, OBSERVE_MESSAGE):
            observations.append([received.envelope.id, context])

    def on_message(received, _):
        try:
            if threading.get_ident() != main_thread:
                raise AssertionError("Runtime business callback left the initialization thread")
            envelope = received.envelope
            if envelope.type != 1:
                return
            if envelope.flag == DROP_REPLY:
                return
            if envelope.flag == REGISTER_OBSERVERS:
                first, second = "first", "second"
                for context in (first, second, first):
                    if not sdk.register_task_callback(CallbackOptions(observe, context)):
                        raise AssertionError("Could not register an observer during dispatch")
            if envelope.flag == EVENT_THEN_REPLY:
                sent = sdk.add_task(TaskOptions(received.client_id, WaitMode.NONE,
                                                EVENT, envelope.payload))
                if not sent:
                    raise AssertionError("Could not enqueue the asynchronous event")
            if envelope.flag == UNRELATED_REPLY_FIRST:
                if not sdk.add_reply(ReplyOptions(received.client_id, envelope.id + 1,
                                                  b"unrelated reply")):
                    raise AssertionError("Could not enqueue the unrelated reply")
            payload = json.dumps(observations).encode() if envelope.flag == READ_OBSERVATIONS else envelope.payload
            if not sdk.add_reply(ReplyOptions(received.client_id, envelope.id, payload)):
                raise AssertionError("Could not enqueue the echo reply")
            emit({"event": "processed", "taskId": envelope.id, "clientId": received.client_id})
        except BaseException as error:
            callback_errors.append(str(error))
            emit({"event": "callback-error", "error": str(error)})

    try:
        if not sdk.set_host_type("native-transport-test") or not sdk.init():
            raise RuntimeError("Runtime initialization failed")
        if not sdk.register_task_callback(CallbackOptions(on_message)):
            raise RuntimeError("Could not register the Runtime business callback")

        deadline = time.monotonic() + 5
        port = None
        while time.monotonic() < deadline:
            pump()
            added = listening_ports() - before
            if added:
                port = min(added)
                break
            time.sleep(0.005)
        if port is None:
            raise RuntimeError("Runtime did not start its WebSocket listener")

        threading.Thread(target=read_commands, daemon=True).start()
        emit({"event": "ready", "port": port, "pid": os.getpid()})
        running = True
        stop_deadline = None
        while running:
            try:
                command = commands.get_nowait()
            except queue.Empty:
                command = None
            if command is not None:
                name = command.get("command")
                if name == "stop":
                    running = False
                elif name == "stop-after":
                    stop_deadline = time.monotonic() + command.get("milliseconds", 100) / 1000
                    emit({"event": "stop-armed", "id": command["id"]})
                elif name == "pause":
                    emit({"event": "paused", "id": command["id"]})
                    time.sleep(command.get("milliseconds", 1500) / 1000)
                    emit({"event": "resumed", "id": command["id"]})
                else:
                    raise RuntimeError("Unknown host command: %r" % command)
            if stop_deadline is not None and time.monotonic() >= stop_deadline:
                running = False
            pump()
            time.sleep(0.001)
        if callback_errors:
            raise RuntimeError("; ".join(callback_errors))
    finally:
        sdk.close()


if __name__ == "__main__":
    main()
