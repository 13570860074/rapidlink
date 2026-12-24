"""标准库端到端集成测试：12500..12529 循环端口探测 WebSocket/HTTP 同端口服务 + 本地文件锁宿主表 + Python ctypes + RuntimeHost ABI v1。"""
import base64
import faulthandler
import gc
import hashlib
import http.client
import json
import os
from pathlib import Path
import queue
import shutil
import socket
import struct
import sys
import tempfile
import threading
import time
import unittest

# 隔离测试运行时目录，避免污染系统当前用户的真实宿主表
_TEST_RUNTIME_DIR = tempfile.mkdtemp(prefix="rapidlink-pytest-")
os.environ["RAPIDLINK_RUNTIME_DIR"] = _TEST_RUNTIME_DIR

LIBRARY = os.path.abspath(sys.argv[1])

# RapidLink 内部传输控制帧常量（对齐 task-manager/core/ 标准 UTF-8 JSON 核心任务类）
FLAG_INIT_HOST = 0xFFFF0001
FLAG_INIT_CLIENT = 0xFFFF0002
FLAG_QUERY_HOST_INFO = 0xFFFF0003
INIT_CLIENT_PAYLOAD = json.dumps({"protocol": "rapidlink", "version": 1}, separators=(",", ":")).encode("utf-8")
EMPTY_JSON_PAYLOAD = b"{}"
WIRE_HEADER = struct.Struct("<IHHQQII")

faulthandler.enable()
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "python"))

from runtime_sdk import (  # noqa: E402
    ABI_VERSION,
    CancelOptions,
    DispatchMode,
    ENVELOPE_VERSION,
    EnvelopeCtrl,
    EventOptions,
    InitOptions,
    MESSAGE_CANCEL,
    MESSAGE_EVENT,
    MESSAGE_REQUEST,
    MESSAGE_RESPONSE,
    ReplyOptions,
    RuntimeCallbacks,
    RuntimeHost,
    StreamOptions,
    StreamType,
    TaskOptions,
    envelope_header_size,
    runtime_host_open,
    runtime_sdk_open,
)


def tearDownModule():
    shutil.rmtree(_TEST_RUNTIME_DIR, ignore_errors=True)


def pack_wire(msg_type, msg_id, flag=0, payload=b"", ctrl=0, seq=0, version=ENVELOPE_VERSION):
    """按 32 字节小端 Envelope v1 线格式打包测试帧。"""
    payload = bytes(payload)
    return WIRE_HEADER.pack(version, msg_type, ctrl, msg_id, seq, flag, len(payload)) + payload


def unpack_wire(frame):
    """按 32 字节小端 Envelope v1 线格式解包测试帧。"""
    if len(frame) < WIRE_HEADER.size:
        raise AssertionError(f"Frame too short: {len(frame)}")
    version, msg_type, ctrl, msg_id, seq, flag, length = WIRE_HEADER.unpack_from(frame, 0)
    if length != len(frame) - WIRE_HEADER.size:
        raise AssertionError(f"Payload length mismatch: {length} != {len(frame) - WIRE_HEADER.size}")
    return {
        "version": version,
        "type": msg_type,
        "ctrl": ctrl,
        "id": msg_id,
        "seq": seq,
        "flag": flag,
        "payload": frame[WIRE_HEADER.size:],
    }


def unpack_host_info(payload):
    """解析 core 标准 UTF-8 JSON 宿主信息载荷。"""
    doc = json.loads(bytes(payload).decode("utf-8"))
    if not isinstance(doc, dict) or "hostPort" not in doc:
        raise AssertionError(f"Invalid HostInfo JSON: {doc}")
    raw_data = doc.get("hostData", "")
    encoding = doc.get("hostDataEncoding", "utf8")
    if isinstance(raw_data, str) and raw_data:
        host_data = base64.b64decode(raw_data) if encoding == "base64" else raw_data.encode("utf-8")
    else:
        host_data = b""
    return {
        "hostPort": int(doc["hostPort"]),
        "processId": int(doc.get("processId", 0)),
        "envelopeProtoVersion": int(doc.get("envelopeProtoVersion", ENVELOPE_VERSION)),
        "hostType": str(doc.get("hostType", "")),
        "domain": str(doc.get("domain", "default")),
        "hostData": host_data,
    }


HOST_PORT_START = 12500
HOST_PORT_END = 12529


def local_http_request(port, method, req_path, headers=None):
    """通过标准库 http.client 请求本机回环信标端口，返回 (status, headers_dict, body_bytes)。"""
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=1.0)
    try:
        conn.request(method, req_path, headers=headers or {})
        resp = conn.getresponse()
        body = resp.read()
        hdrs = {k.lower(): v for k, v in resp.getheaders()}
        return resp.status, hdrs, body
    finally:
        conn.close()


class Peer:
    """基于标准库 socket 的最小 WebSocket 客户端桩，模拟 core 标准 JSON 控制握手与 32 字节信封收发。"""

    def __init__(self, port, envelope_version=ENVELOPE_VERSION, expected_host_type=None):
        self.port = port
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=1.5)
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        request = (
            f"GET / HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nUpgrade: websocket\r\n"
            f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n"
            f"Sec-WebSocket-Version: 13\r\n\r\n"
        )
        self.socket.sendall(request.encode("ascii"))
        response = b""
        while not response.endswith(b"\r\n\r\n"):
            response += self.exact(1)
        accept = base64.b64encode(
            hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")).digest()
        )
        if b" 101 " not in response or accept not in response:
            self.close()
            raise AssertionError(response)

        init_reply = unpack_wire(self.receive())
        if (
            init_reply["version"] != ENVELOPE_VERSION
            or init_reply["id"] != 0
            or init_reply["type"] != MESSAGE_REQUEST
            or init_reply["flag"] != FLAG_INIT_HOST
        ):
            self.close()
            raise AssertionError(f"Invalid InitHost envelope: {init_reply}")

        self.host_info = unpack_host_info(init_reply["payload"])
        if expected_host_type is not None and self.host_info["hostType"] != expected_host_type:
            self.close()
            raise ConnectionRefusedError("Port belongs to a different host instance")

        self.send(
            pack_wire(
                MESSAGE_REQUEST,
                0,
                flag=FLAG_INIT_CLIENT,
                payload=INIT_CLIENT_PAYLOAD,
                version=envelope_version,
            )
        )
        if envelope_version < ENVELOPE_VERSION:
            downgraded = unpack_wire(self.receive())
            assert downgraded["flag"] == FLAG_INIT_HOST

    def exact(self, length):
        result = b""
        while len(result) < length:
            part = self.socket.recv(length - len(result))
            if not part:
                raise EOFError("WebSocket closed")
            result += part
        return result

    def send(self, data, opcode=2):
        mask = os.urandom(4)
        header = bytes([0x80 | opcode])
        if len(data) < 126:
            header += bytes([0x80 | len(data)])
        elif len(data) < 65536:
            header += b"\xfe" + struct.pack("!H", len(data))
        else:
            header += b"\xff" + struct.pack("!Q", len(data))
        masked = bytes(value ^ mask[i % 4] for i, value in enumerate(data))
        self.socket.sendall(header + mask + masked)

    def receive(self):
        while True:
            head = self.exact(2)
            opcode = head[0] & 0x0F
            length = head[1] & 127
            if length == 126:
                length = struct.unpack("!H", self.exact(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", self.exact(8))[0]
            mask = self.exact(4) if (head[1] & 128) else None
            data = self.exact(length)
            payload = bytes(value ^ mask[i % 4] for i, value in enumerate(data)) if mask else data
            if opcode == 8:
                raise EOFError("WebSocket closed by server")
            if opcode == 9:
                self.send(payload, opcode=10)
                continue
            return payload

    def close(self):
        try:
            self.socket.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.socket.close()


class RuntimeHostTests(unittest.TestCase):
    def setUp(self):
        self.peers = []
        self.host = runtime_host_open(LIBRARY)
        self.addCleanup(self._cleanup)
        self.assertIsInstance(self.host, RuntimeHost)
        self.assertEqual(self.host.abi_version(), ABI_VERSION)
        self.assertEqual(self.host.envelope_version(), ENVELOPE_VERSION)
        self.assertEqual(envelope_header_size(), 32)
        self.assertEqual(self.host.bound_port(), 0)
        self.assertEqual(self.host.on(RuntimeCallbacks()), 0)
        self.assertEqual(self.host.on_task(None), 0)

        self.wake_event = threading.Event()
        self.opened = []
        self.closed = []
        self.tasks = []
        self.streams = []
        self.events = []
        self.cancels = []
        self.replies = []
        self.on_task_hook = None

        self.listener_id = self.host.on(
            RuntimeCallbacks(
                on_open=lambda cid: self.opened.append(cid),
                on_close=lambda cid: self.closed.append(cid),
                on_task=self._handle_task,
                on_stream=lambda cid, env: self.streams.append((cid, env)),
                on_event=lambda cid, env: self.events.append((cid, env)),
                on_cancel=lambda cid, env: self.cancels.append((cid, env)),
                on_reply=lambda cid, env: self.replies.append((cid, env)),
            )
        )
        self.assertGreater(self.listener_id, 0)

        self.domain_name = f"pytest-dom-{os.getpid()}"
        self.host_name = f"python-runtime-test-{os.getpid()}"
        self.initial_meta = '{"workspace":"assembly-A"}'
        self.assertTrue(
            self.host.init(
                InitOptions(
                    dispatch_mode=DispatchMode.EXTERNAL,
                    host_type=self.host_name,
                    domain=self.domain_name,
                    host_data=self.initial_meta,
                    on_wakeup=self.wake_event.set,
                )
            )
        )
        self.assertGreater(self.host.bound_port(), 0)
        self.assertTrue(
            self.host.init_ex(
                InitOptions(
                    dispatch_mode=DispatchMode.EXTERNAL,
                    host_type=self.host_name,
                    domain=self.domain_name,
                    host_data=self.initial_meta,
                    on_wakeup=self.wake_event.set,
                )
            )
        )
        gc.collect()

    def _cleanup(self):
        for peer in self.peers:
            peer.close()
        self.peers.clear()
        if getattr(self, "host", None) is not None:
            self.host.close()
            self.host = None

    def tearDown(self):
        self._cleanup()

    def _handle_task(self, client_id, envelope):
        self.tasks.append((client_id, envelope))
        if self.on_task_hook is not None:
            self.on_task_hook(client_id, envelope)

    def poll_until(self, predicate, timeout=4.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.host.poll()
            if predicate():
                return True
            self.wake_event.wait(0.005)
            self.wake_event.clear()
        self.host.poll()
        return bool(predicate())

    def connect_peer(self, envelope_version=ENVELOPE_VERSION):
        before = len(self.opened)
        port = self.host.bound_port()
        self.assertGreater(port, 0)
        peer = Peer(port, envelope_version=envelope_version, expected_host_type=self.host_name)
        self.peers.append(peer)
        self.assertTrue(self.poll_until(lambda: len(self.opened) > before))
        return peer, self.opened[-1]

    def test_file_registry_http_beacon_and_host_data(self):
        """验证本地文件锁宿主表、宿主互发现 list_hosts、set_host_data 及 HTTP 信标（含 PNA 跨域头且零伪造连接）。"""
        port = self.host.bound_port()
        pid = os.getpid()
        host_file = Path(_TEST_RUNTIME_DIR) / self.domain_name / "hosts" / f"{pid}-{port}.json"
        self.assertTrue(host_file.is_file(), f"Expected host lock file at {host_file}")

        # 1. list_hosts 读取 UTF-8 自定义数据
        live = self.host.list_hosts()
        self.assertEqual(len(live), 1)
        self.assertEqual(live[0].host_port, port)
        self.assertEqual(live[0].process_id, pid)
        self.assertEqual(live[0].host_type, self.host_name)
        self.assertEqual(live[0].domain, self.domain_name)
        self.assertEqual(live[0].host_data, self.initial_meta.encode("utf-8"))

        # 2. 更新任意二进制 hostData（包含 0x00 与非 UTF-8 字节），验证 JSON 自动使用 base64 编码
        binary_meta = b"\x00\x01\xfe\xffrapidlink-bin"
        self.assertTrue(self.host.set_host_data(binary_meta))
        raw_doc = json.loads(host_file.read_text(encoding="utf-8"))
        self.assertEqual(raw_doc["hostDataEncoding"], "base64")
        self.assertEqual(base64.b64decode(raw_doc["hostData"]), binary_meta)
        self.assertEqual(self.host.list_hosts()[0].host_data, binary_meta)

        # 3. 验证端口位于 12500..12529 区间，且每条 WebSocket 同端口提供 HTTP 发现接口（绝不触发宿主 on_open）
        self.assertGreaterEqual(port, HOST_PORT_START)
        self.assertLessEqual(port, HOST_PORT_END)

        status, hdrs, body = local_http_request(port, "GET", "/.rapidlink/v1/hosts")
        self.assertEqual(status, 200)
        self.assertEqual(hdrs.get("access-control-allow-private-network"), "true")
        self.assertEqual(hdrs.get("access-control-allow-origin"), "*")
        hosts_doc = json.loads(body.decode("utf-8"))
        self.assertEqual(hosts_doc["magic"], "RAPIDLINK_V1")
        self.assertEqual(hosts_doc["domain"], self.domain_name)
        self.assertEqual(len(hosts_doc["hosts"]), 1)
        self.assertEqual(hosts_doc["hosts"][0]["hostPort"], port)

        # 验证 /.rapidlink/v1/info 返回当前端口宿主自身信息
        info_status, _, info_body = local_http_request(port, "GET", "/.rapidlink/v1/info")
        self.assertEqual(info_status, 200)
        info_doc = json.loads(info_body.decode("utf-8"))
        self.assertEqual(info_doc["host"]["hostPort"], port)
        self.assertEqual(info_doc["host"]["hostType"], self.host_name)

        # 验证 OPTIONS Private Network Access 预检请求
        opt_status, opt_hdrs, _ = local_http_request(
            port,
            "OPTIONS",
            "/.rapidlink/v1/hosts",
            headers={
                "Access-Control-Request-Method": "GET",
                "Access-Control-Request-Private-Network": "true",
            },
        )
        self.assertEqual(opt_status, 204)
        self.assertEqual(opt_hdrs.get("access-control-allow-private-network"), "true")

        # 验证非发现路由不被 FRuntimeHostService 误拦截（默认未注册其他业务路由时返回 404）
        other_status, _, _ = local_http_request(port, "GET", "/api/custom-health")
        self.assertEqual(other_status, 404)

        # HTTP 请求全程零 WebSocket 伪连接，宿主侧 on_open 必须为 0
        self.host.poll()
        self.assertEqual(len(self.opened), 0)

        # 4. WebSocket 连接后通过 FLAG_QUERY_HOST_INFO 查询实时二进制元数据，且用户 flag=1 正常投递给业务 on_task
        peer, _ = self.connect_peer()
        peer.send(
            pack_wire(
                MESSAGE_REQUEST,
                77,
                flag=FLAG_QUERY_HOST_INFO,
                payload=EMPTY_JSON_PAYLOAD,
                ctrl=int(EnvelopeCtrl.EXPECT_REPLY),
            )
        )
        info_frame = None
        deadline = time.monotonic() + 2.0
        while time.monotonic() < deadline:
            self.host.poll()
            try:
                peer.socket.settimeout(0.02)
                info_frame = unpack_wire(peer.receive())
                break
            except (TimeoutError, socket.timeout):
                continue
        peer.socket.settimeout(1.5)
        self.assertIsNotNone(info_frame)
        self.assertEqual(info_frame["type"], MESSAGE_RESPONSE)
        self.assertEqual(info_frame["id"], 77)
        queried = unpack_host_info(info_frame["payload"])
        self.assertEqual(queried["hostPort"], port)
        self.assertEqual(queried["hostData"], binary_meta)

        # 用户业务侧现可自由使用 flag=1 / flag=2 等低段位 flag，绝不被传输层拦截
        peer.send(pack_wire(MESSAGE_REQUEST, 79, flag=1, payload=b"user-flag-1"))
        self.assertTrue(self.poll_until(lambda: len(self.tasks) == 1))
        self.assertEqual(self.tasks[0][1].flag, 1)
        self.assertEqual(self.tasks[0][1].payload, b"user-flag-1")

    def test_backward_compat_aliases_and_owned_loop(self):
        """验证 runtime_sdk_open 兼容别名与 OWNED 阻塞事件循环的跨线程 stop 退出。"""
        self.host.destroy()
        self.assertEqual(self.host.bound_port(), 0)
        self.assertTrue(
            self.host.init(InitOptions(dispatch_mode=DispatchMode.OWNED, host_type=self.host_name))
        )
        stopper = threading.Thread(target=lambda: (time.sleep(0.03), self.host.stop()))
        stopper.start()
        self.assertTrue(self.host.run())
        stopper.join(2)
        self.assertFalse(stopper.is_alive())

        alias_check = runtime_sdk_open(LIBRARY)
        self.assertIsInstance(alias_check, RuntimeHost)

    def test_task_roundtrip_async_sync_and_nested_sync(self):
        """验证入站请求回复、task_async、task_sync、嵌套同步等待及 is_in_sync_wait 状态。"""
        peer, client_id = self.connect_peer(envelope_version=ENVELOPE_VERSION)

        def echo_hook(cid, env):
            if env.flag == 0xFEDCBA98:
                self.assertTrue(self.host.reply(ReplyOptions(cid, env.id, payload=env.payload)))

        self.on_task_hook = echo_hook
        raw_payload = bytes(range(128)) + b"\x00ok\xff"
        valid_req = pack_wire(MESSAGE_REQUEST, 11, flag=0xFEDCBA98, payload=raw_payload, ctrl=int(EnvelopeCtrl.EXPECT_REPLY))
        bad_len = bytearray(valid_req)
        bad_len[28:32] = struct.pack("<I", 1)
        bad_ver = pack_wire(MESSAGE_REQUEST, 11, flag=0xFEDCBA98, payload=raw_payload, version=ENVELOPE_VERSION + 1)
        for malformed in (valid_req[:16], valid_req + b"x", bytes(bad_len), bad_ver):
            peer.send(malformed)
        peer.send(valid_req)

        self.assertTrue(self.poll_until(lambda: len(self.tasks) == 1))
        reply_frame = unpack_wire(peer.receive())
        self.assertEqual(reply_frame["type"], MESSAGE_RESPONSE)
        self.assertEqual(reply_frame["id"], 11)
        self.assertEqual(reply_frame["payload"], raw_payload)

        async_results = []
        self.assertTrue(
            self.host.task_async(
                TaskOptions(client_id=client_id, flag=7100, payload=b"ping-async"),
                callback=lambda cid, rep: async_results.append((cid, rep)),
            )
        )
        outbound = unpack_wire(peer.receive())
        self.assertEqual(outbound["type"], MESSAGE_REQUEST)
        self.assertEqual(outbound["ctrl"], int(EnvelopeCtrl.EXPECT_REPLY))
        self.assertEqual(outbound["flag"], 7100)
        self.assertEqual(outbound["id"] % 2, 0)
        peer.send(pack_wire(MESSAGE_RESPONSE, outbound["id"], payload=b"pong-async"))
        self.assertTrue(self.poll_until(lambda: len(async_results) == 1))
        self.assertEqual(async_results[0][0], client_id)
        self.assertEqual(async_results[0][1].payload, b"pong-async")

        sync_states = []

        def nested_hook(cid, env):
            if env.flag == 8100:
                sync_states.append(self.host.is_in_sync_wait())
                inner = self.host.task_sync(TaskOptions(client_id=cid, flag=8200, payload=b"inner-req"))
                sync_states.append(inner.payload if inner else None)
                self.host.reply(ReplyOptions(cid, env.id, payload=b"nested-done"))

        self.on_task_hook = nested_hook

        def peer_responder():
            outer_req = unpack_wire(peer.receive())
            assert outer_req["flag"] == 8000
            peer.send(pack_wire(MESSAGE_REQUEST, 41, flag=8100, ctrl=int(EnvelopeCtrl.EXPECT_REPLY)))
            inner_req = unpack_wire(peer.receive())
            assert inner_req["flag"] == 8200
            peer.send(pack_wire(MESSAGE_RESPONSE, inner_req["id"], payload=b"inner-ok"))
            nested_rep = unpack_wire(peer.receive())
            assert nested_rep["id"] == 41 and nested_rep["payload"] == b"nested-done"
            peer.send(pack_wire(MESSAGE_RESPONSE, outer_req["id"], payload=b"outer-ok"))

        worker = threading.Thread(target=peer_responder)
        worker.start()
        self.assertFalse(self.host.is_in_sync_wait())
        outer_reply = self.host.task_sync(TaskOptions(client_id=client_id, flag=8000, payload=b"outer-req"))
        worker.join(3)
        self.assertFalse(worker.is_alive())
        self.assertFalse(self.host.is_in_sync_wait())
        self.assertIsNotNone(outer_reply)
        self.assertEqual(outer_reply.payload, b"outer-ok")
        self.assertEqual(sync_states, [True, b"inner-ok"])

    def test_stream_and_event_sequential_seq_and_disconnect_cleanup(self):
        """验证出站流与事件订阅统一通过 next_task_id 分配递增偶数 seq、重复订阅更新及断连清理。"""
        peer, client_id = self.connect_peer()

        id_before = self.host.next_task_id()
        stream_id = self.host.stream(
            StreamOptions(client_id=client_id, flag=500, payload=b"s-open", stream_type=StreamType.OPEN)
        )
        self.assertEqual(stream_id, id_before + 2)
        self.assertEqual(
            self.host.stream(
                StreamOptions(client_id=client_id, task_id=stream_id, payload=b"s-frame", stream_type=StreamType.FRAME)
            ),
            stream_id,
        )
        self.assertEqual(
            self.host.stream(
                StreamOptions(client_id=client_id, task_id=stream_id, payload=b"s-end", stream_type=StreamType.END)
            ),
            stream_id,
        )

        f1 = unpack_wire(peer.receive())
        f2 = unpack_wire(peer.receive())
        f3 = unpack_wire(peer.receive())
        self.assertEqual([f1["seq"], f2["seq"], f3["seq"]], [stream_id + 2, stream_id + 4, stream_id + 6])
        self.assertEqual(self.host.next_task_id(), f3["seq"] + 2)
        self.assertEqual([f1["ctrl"], f2["ctrl"], f3["ctrl"]], [int(EnvelopeCtrl.OPEN), 0, int(EnvelopeCtrl.END)])

        peer.send(pack_wire(MESSAGE_EVENT, 901, flag=333, payload=b"filter-v1", ctrl=int(EnvelopeCtrl.OPEN), seq=1))
        self.assertTrue(self.poll_until(lambda: self.host.event_count(333) == 1))
        peer.send(pack_wire(MESSAGE_EVENT, 901, flag=333, payload=b"filter-v2", ctrl=int(EnvelopeCtrl.OPEN), seq=2))
        self.assertTrue(self.poll_until(lambda: len(self.events) == 2))
        self.assertEqual(self.host.event_count(333), 1)
        items = self.host.event_envelopes(333)
        self.assertEqual(len(items), 1)
        self.assertEqual(items[0].envelope.payload, b"filter-v2")

        self.assertTrue(self.host.event(EventOptions(client_id=client_id, event_id=901, payload=b"ev-1")))
        ev1 = unpack_wire(peer.receive())
        self.assertEqual((ev1["type"], ev1["id"], ev1["flag"], ev1["payload"]), (MESSAGE_EVENT, 901, 333, b"ev-1"))
        self.assertTrue(ev1["seq"] > 0 and ev1["seq"] % 2 == 0)

        def reply_event():
            ev2 = unpack_wire(peer.receive())
            assert ev2["seq"] > ev1["seq"] and ev2["seq"] % 2 == 0 and (ev2["ctrl"] & int(EnvelopeCtrl.EXPECT_REPLY)) != 0
            peer.send(pack_wire(MESSAGE_RESPONSE, ev2["id"], seq=ev2["seq"], payload=b"ev-2-ack"))

        ev_worker = threading.Thread(target=reply_event)
        ev_worker.start()
        ev_reply = self.host.event_sync(EventOptions(client_id=client_id, event_id=901, payload=b"ev-2"))
        ev_worker.join(3)
        self.assertIsNotNone(ev_reply)
        self.assertEqual(ev_reply.payload, b"ev-2-ack")

        cancelled_async = queue.Queue()
        self.assertTrue(
            self.host.task_async(
                TaskOptions(client_id=client_id, flag=9999, payload=b"hang"),
                callback=lambda cid, rep: cancelled_async.put((cid, rep)),
            )
        )
        _ = unpack_wire(peer.receive())
        peer.close()
        self.assertTrue(self.poll_until(lambda: client_id in self.closed))
        self.assertEqual(cancelled_async.get(timeout=2), (client_id, None))
        self.assertEqual(self.host.event_count(), 0)
        self.assertEqual(self.events[-1][1].ctrl, int(EnvelopeCtrl.END))
        self.assertEqual(self.events[-1][1].id, 901)

    def test_cancel_outbound_and_inbound(self):
        """验证主动取消挂起的异步任务以及接收客户端发来的取消帧。"""
        peer, client_id = self.connect_peer()
        outcomes = []
        self.assertTrue(
            self.host.task_async(
                TaskOptions(client_id=client_id, flag=6100, payload=b"work"),
                callback=lambda cid, rep: outcomes.append((cid, rep)),
            )
        )
        sent = unpack_wire(peer.receive())
        self.assertTrue(self.host.cancel(CancelOptions(client_id=client_id, task_id=sent["id"], payload=b"abort")))
        cancel_wire = unpack_wire(peer.receive())
        self.assertEqual((cancel_wire["type"], cancel_wire["id"], cancel_wire["payload"]), (MESSAGE_CANCEL, sent["id"], b"abort"))
        self.assertEqual(outcomes, [(client_id, None)])

        peer.send(pack_wire(MESSAGE_CANCEL, 777, payload=b"peer-cancel"))
        self.assertTrue(self.poll_until(lambda: len(self.cancels) == 1))
        self.assertEqual(self.cancels[0][1].id, 777)
        self.assertEqual(self.cancels[0][1].payload, b"peer-cancel")


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]] + sys.argv[2:], verbosity=2)
