"""跨进程 Client 测试。Host 只在所属线程处理业务。"""
import os
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

if os.name == "nt" and os.environ.get("RAPIDLINK_TEST_DLL_DIR") and hasattr(os, "add_dll_directory"):
    _dll_dir = os.add_dll_directory(os.environ["RAPIDLINK_TEST_DLL_DIR"])

root = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(root / "client/python"), str(root / "host/python")]
from runtime_sdk import InitOptions, RuntimeHost, RuntimeSdkError
from rapidlink_client import EnvelopeCtrl, RuntimeClient, StreamType


def serve(path):
    ready = threading.Event()
    with RuntimeHost(path) as host:
        assert host.init_external(InitOptions("python-echo", b"\x01\x00"), ready.set)

        def handle(cid, msg):
            adapter = host.adapter(cid)
            assert msg.ctrl & EnvelopeCtrl.END or adapter.is_fast_channel()
            assert host.client_info(cid).metadata == b"\x02\x00"
            if msg.flag == 9:
                return
            payload = msg.payload
            if msg.flag == 31:
                items = host.event_envelopes(30)
                payload = bytes([len(items)])
                if len(items) == 1:
                    payload += adapter.event_sync(items[0].id, b"push").payload
            if msg.flag == 2:
                target = bytearray(64)
                reply = adapter.task_sync(3, payload, target)
                assert reply.ctrl == 0 and reply.payload.obj is target
                payload = bytes(reply.payload)
            if msg.ctrl & EnvelopeCtrl.EXPECT_REPLY:
                assert adapter.reply(msg.id, payload, msg.seq)
                assert not adapter.reply(msg.id, payload, msg.seq)

        host.on_task(handle)
        host.on_stream(handle)
        host.on_event(handle)
        closed = []
        host.on_close(closed.append)
        print(host.host_info().host_port, flush=True)
        while not closed:
            assert ready.wait(8)
            ready.clear()
            while host.poll():
                pass


def run(path, port):
    ready = threading.Event()
    with RuntimeClient(path) as client:
        assert client.init_external(ready.set)
        assert any(h.host_port == port for h in client.list_hosts())

        def wait_for(items):
            deadline = time.monotonic() + 6
            while not items:
                assert time.monotonic() < deadline
                ready.wait(0.02)
                ready.clear()
                while client.poll():
                    pass

        def reverse(cid, msg):
            a = client.adapter(cid)
            assert a.is_waiting_sync()
            assert a.reply(msg.id, a.task_sync(4, msg.payload).payload + b"!", msg.seq)

        assert client.on_task(reverse)
        opened, done, closed = [], [], []
        client.on_close(closed.append)
        # 连接已成功。业务回调与报告函数抛错都不能中断后续派发。
        errors = []

        def report(error):
            errors.append(str(error))
            raise ValueError("diagnostic error")

        def connected(adapter):
            opened.append(adapter)
            raise ValueError("connection callback")

        client.on_callback_error = report
        assert client.connect(port, connected, b"\x02\x00")
        wait_for(opened)
        assert errors == ["connection callback"]
        client.on_callback_error = None
        a = opened[0]
        assert a.is_fast_channel() and a.host_info().metadata == b"\x01\x00"
        buf = bytearray(32)
        result = a.task_sync(2, b"abc\x00", buf)
        assert result.ctrl == 0 and result.payload.obj is buf and result.payload == b"abc\x00!"
        short = bytearray(b"!")
        result = a.task_sync(1, b"data", short)
        assert result.ctrl == 0 and result.payload == b"data" and short == b"!"
        assert result.payload.obj is not short and not result.payload.readonly
        reused = a.task_sync(1, b"more", result.payload)
        assert reused.payload.obj is result.payload.obj and result.payload == b"more"
        view = memoryview(buf)[3:7]
        assert a.task_sync(1, b"abcd", view).payload.obj is buf and buf[3:7] == b"abcd"
        assert a.task_sync(1, buffer=buf).payload_len == 0
        assert a.task_sync(1).payload == b""
        try:
            a.task_sync(1, buffer=b"read-only")
        except ValueError:
            pass
        else:
            raise AssertionError("read-only destination accepted")
        assert a.task_async(1, b"x", done.append) & 1
        wait_for(done)
        assert done.pop().payload == b"x"
        # 未指定单次回调时，回复仍应携带连接 ID 交给全局监听。
        replies = []
        assert client.on_reply(lambda cid, msg: replies.append((cid, msg.payload)))
        assert a.task_async(1, b"global")
        wait_for(replies)
        assert replies == [(a.client_id, b"global")]

        stream = a.stream_sync(flag=7, stream_type=StreamType.OPEN)
        assert stream.seq > 0
        assert a.stream_async(stream.id, 7, b"frame", callback=done.append)
        wait_for(done)
        frame = done.pop()
        assert frame.id == stream.id and frame.seq > stream.seq and frame.payload == b"frame"

        event_id = a.subscribe(8)
        assert a.event_sync(event_id, b"event").payload == b"event"
        assert a.event_async(event_id, b"async", done.append)
        wait_for(done)
        assert done.pop().payload == b"async"
        assert len(replies) == 1
        assert a.unsubscribe(event_id)
        calls = []

        def first(msg):
            calls.append((1, msg.payload))
            return b"first"

        def second(msg):
            calls.append((2, msg.payload))
            return b"second"

        source = bytearray(b"a\0b")
        h1 = a.subscribe(30, source, first)
        source[0] = 99
        h2 = a.subscribe(30, b"a\0b", second)
        assert h1 and h2 and h1 != h2
        assert a.task_sync(31).payload == b"\x01second"
        assert calls == [(1, b"push"), (2, b"push")]
        assert a.unsubscribe(h2) and not a.unsubscribe(h2)
        assert a.task_sync(31).payload == b"\x01first"
        assert calls[-1] == (1, b"push")
        assert a.subscribe(30, source, first)
        assert a.task_sync(31).payload == b"\x02"
        assert a.unsubscribe(first) and not a.unsubscribe(h1)
        assert a.task_sync(31).payload == b"\x00"
        assert a.subscribe(30, second)
        assert a.cancel(a.task_async(9, callback=done.append))
        wait_for(done)
        assert done == [None]
        assert a.close()
        wait_for(closed)
        assert a.client_id == 0 and a.task(1) == 0 and not a.unsubscribe(second)


if __name__ == "__main__":
    if sys.argv[1] == "--host":
        serve(sys.argv[2])
    else:
        expected = ("Missing export runtime_sync_task", "Runtime ABI version mismatch", "Envelope version mismatch")
        for path, message in zip(sys.argv[3:], expected):
            try:
                RuntimeHost(path).close()
            except RuntimeSdkError as error:
                assert message in str(error)
            else:
                raise AssertionError(f"Accepted incompatible library {path}")
        for cls, path in [(RuntimeHost, sys.argv[1]), (RuntimeClient, sys.argv[2])]:
            endpoint = cls(path)
            assert (endpoint.abi_version(), endpoint.envelope_version()) == (1, 1)
            endpoint.close()
            endpoint.close()
            assert (endpoint.abi_version(), endpoint.envelope_version()) == (1, 1)
            assert not endpoint.poll() and not endpoint.off(1)
            assert not endpoint.on_task(lambda *_: None)
        with tempfile.TemporaryDirectory() as temp:
            os.environ["RAPIDLINK_RUNTIME_DIR"] = temp
            child = subprocess.Popen([sys.executable, "-B", __file__, "--host", sys.argv[1]], stdout=subprocess.PIPE)
            try:
                run(sys.argv[2], int(child.stdout.readline()))
                assert child.wait(timeout=5) == 0
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait()
