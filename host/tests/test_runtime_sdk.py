"""标准库端到端集成测试：宿主端口选择、WebSocket/HTTP 同端口服务、本地文件锁宿主表及 Python ctypes RuntimeHost ABI v1。"""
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
import weakref

# 隔离测试运行时目录，避免污染系统当前用户的真实宿主表
_TEST_RUNTIME_DIR = tempfile.mkdtemp(prefix="rapidlink-pytest-")
os.environ["RAPIDLINK_RUNTIME_DIR"] = _TEST_RUNTIME_DIR

LIBRARY = os.path.abspath(sys.argv[1])

# RapidLink 内部传输控制帧常量（对齐 protocol/core/ 标准 UTF-8 JSON 核心任务类）
FLAG_INIT_HOST = 0xFFFF0001
FLAG_INIT_CLIENT = 0xFFFF0002
FLAG_QUERY_HOST_INFO = 0xFFFF0003
FLAG_CREATE_FAST_CHANNEL = 0xFFFF0005
INIT_CLIENT_PAYLOAD = json.dumps({"protocol": "rapidlink", "version": 1}, separators=(",", ":")).encode("utf-8")
EMPTY_JSON_PAYLOAD = b"{}"
WIRE_SYNC = 0x0008
WIRE_HEADER = struct.Struct("<IHHQQQQII")

faulthandler.enable()
_TEST_DLL_COOKIE = None
if os.name == "nt" and hasattr(os, "add_dll_directory"):
    _dll_dir = os.environ.get("RAPIDLINK_TEST_DLL_DIR")
    if _dll_dir and os.path.isdir(_dll_dir):
        _TEST_DLL_COOKIE = os.add_dll_directory(_dll_dir)
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "python"))

from runtime_sdk import (  # noqa: E402
    ABI_VERSION,
    CancelOptions,
    ENVELOPE_VERSION,
    EnvelopeCtrl,
    EventOptions,
    InitOptions,
    MESSAGE_CANCEL,
    MESSAGE_EVENT,
    MESSAGE_REQUEST,
    MESSAGE_RESPONSE,
    MESSAGE_STREAM,
    ReplyOptions,
    RuntimeCallbacks,
    RuntimeHost,
    RuntimeSdkError,
    StreamOptions,
    StreamType,
    TaskOptions,
    envelope_header_size,
    runtime_host_open,
)


def tearDownModule():
    shutil.rmtree(_TEST_RUNTIME_DIR, ignore_errors=True)


def pack_wire(msg_type, msg_id, flag=0, payload=b"", ctrl=0, seq=0, version=ENVELOPE_VERSION, causality_id=0):
    """按 48 字节小端 Envelope v1 线格式打包测试帧。"""
    payload = bytes(payload)
    return WIRE_HEADER.pack(version, msg_type, ctrl, msg_id, seq, causality_id, 0, flag, len(payload)) + payload


def unpack_wire(frame):
    """按 48 字节小端 Envelope v1 线格式解包测试帧。"""
    if len(frame) < WIRE_HEADER.size:
        raise AssertionError(f"Frame too short: {len(frame)}")
    version, msg_type, ctrl, msg_id, seq, causality_id, reserved, flag, length = WIRE_HEADER.unpack_from(frame, 0)
    if length != len(frame) - WIRE_HEADER.size:
        raise AssertionError(f"Payload length mismatch: {length} != {len(frame) - WIRE_HEADER.size}")
    return {
        "version": version,
        "type": msg_type,
        "ctrl": ctrl,
        "id": msg_id,
        "seq": seq,
        "causality_id": causality_id,
        "reserved": reserved,
        "flag": flag,
        "payload": frame[WIRE_HEADER.size:],
    }


def unpack_host_info(payload):
    """解析 core 标准 UTF-8 JSON 宿主信息载荷。"""
    doc = json.loads(bytes(payload).decode("utf-8"))
    if not isinstance(doc, dict) or "hostPort" not in doc:
        raise AssertionError(f"Invalid HostInfo JSON: {doc}")
    raw_metadata = doc.get("metadata", "")
    encoding = doc.get("metadataEncoding", "utf8")
    if isinstance(raw_metadata, str) and raw_metadata:
        metadata = base64.b64decode(raw_metadata) if encoding == "base64" else raw_metadata.encode("utf-8")
    else:
        metadata = b""
    return {
        "hostPort": int(doc["hostPort"]),
        "processId": int(doc.get("processId", 0)),
        "envelopeProtoVersion": int(doc.get("envelopeProtoVersion", ENVELOPE_VERSION)),
        "hostType": str(doc.get("hostType", "")),
        "metadata": metadata,
    }


HOST_PORT_START = 12500
MAX_LISTEN_ATTEMPTS = 30


def local_http_request(port, method, req_path, headers=None, body=None):
    """通过标准库 http.client 请求本机回环信标端口，返回 (status, headers_dict, body_bytes)。"""
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=1.0)
    try:
        conn.request(method, req_path, body=body, headers=headers or {})
        resp = conn.getresponse()
        body = resp.read()
        hdrs = {k.lower(): v for k, v in resp.getheaders()}
        return resp.status, hdrs, body
    finally:
        conn.close()


class Peer:
    """基于标准库 socket 的最小 WebSocket 客户端桩，模拟 core 标准 JSON 控制握手与 48 字节信封收发。"""

    def __init__(self, port, expected_host_type=None, init_payload=None, offer_version=None):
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

        if offer_version is not None:
            self.send(pack_wire(MESSAGE_REQUEST, 0, FLAG_INIT_CLIENT, INIT_CLIENT_PAYLOAD, version=offer_version))
        init_reply = unpack_wire(self.receive())
        if (
            init_reply["version"] != ENVELOPE_VERSION
            or init_reply["id"] != 0
            or init_reply["type"] != MESSAGE_REQUEST
            or init_reply["flag"] != FLAG_INIT_HOST
        ):
            self.close()
            raise AssertionError(f"Invalid InitHost envelope: {init_reply}")

        self.sync_flag = json.loads(init_reply["payload"]).get("syncFlag")
        self.host_info = unpack_host_info(init_reply["payload"])
        if expected_host_type is not None and self.host_info["hostType"] != expected_host_type:
            self.close()
            raise ConnectionRefusedError("Port belongs to a different host instance")

        if offer_version is None or offer_version > init_reply["version"]:
            self.send(pack_wire(
                MESSAGE_REQUEST, 0, FLAG_INIT_CLIENT,
                INIT_CLIENT_PAYLOAD if init_payload is None else init_payload,
                version=init_reply["version"],
            ))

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


class EnvelopeConstantsTests(unittest.TestCase):
    def test_v1_wire_values(self):
        self.assertEqual((MESSAGE_EVENT, MESSAGE_CANCEL), (4, 5))
        self.assertEqual((EnvelopeCtrl.ERROR, EnvelopeCtrl.EXPECT_REPLY), (0x0004, 0x0010))
        self.assertFalse(hasattr(EnvelopeCtrl, "SYNC"))


class RuntimeHostTests(unittest.TestCase):
    def setUp(self):
        self.peers = []
        self.host = runtime_host_open(LIBRARY)
        self.addCleanup(self._cleanup)
        self.assertIsInstance(self.host, RuntimeHost)
        self.assertEqual(self.host.abi_version(), ABI_VERSION)
        self.assertEqual(self.host.envelope_version(), ENVELOPE_VERSION)
        self.assertEqual(envelope_header_size(), 48)
        self.assertIsNone(self.host.host_info())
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
        self.close_snapshots = {}
        self.clients_during_close = {}

        def _handle_close(cid):
            self.closed.append(cid)
            self.close_snapshots[cid] = self.host.client_info(cid)
            self.clients_during_close[cid] = self.host.list_clients()

        self.listener_id = self.host.on(
            RuntimeCallbacks(
                on_open=lambda cid: self.opened.append(cid),
                on_close=_handle_close,
                on_task=self._handle_task,
                on_stream=lambda cid, env: self.streams.append((cid, env)),
                on_event=lambda cid, env: self.events.append((cid, env)),
                on_cancel=lambda cid, env: self.cancels.append((cid, env)),
                on_reply=lambda cid, env: self.replies.append((cid, env)),
            )
        )
        self.assertGreater(self.listener_id, 0)

        self.host_name = f"python-runtime-test-{os.getpid()}"
        self.initial_meta = b"\x00\x01\xfe\xffrapidlink-bin"
        self.assertTrue(
            self.host.init_external(
                InitOptions(
                    host_type=self.host_name,
                    metadata=self.initial_meta,
                ),
                on_wakeup=self.wake_event.set,
            )
        )
        self_info = self.host.host_info()
        self.assertIsNotNone(self_info)
        self.assertGreater(self_info.host_port, 0)
        self.assertTrue(
            self.host.init_external(
                InitOptions(
                    host_type=self.host_name,
                    metadata=self.initial_meta,
                ),
                on_wakeup=self.wake_event.set,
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

    def test_idle_wrapper_cannot_destroy_another_host(self):
        port = self.host.host_info().host_port
        with runtime_host_open(LIBRARY) as other:
            listener = other.on_open(lambda cid: None)
            self.assertGreater(listener, 0)
            self.assertFalse(other.init_external())
            other.destroy()
            self.assertFalse(other.off(listener))
            self.assertEqual(self.host.host_info().host_port, port)
        self.assertEqual(self.host.host_info().host_port, port)
        self.assertTrue(self.host.off(self.listener_id))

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

    def connect_peer(self, init_payload=None):
        before = len(self.opened)
        info = self.host.host_info()
        self.assertIsNotNone(info)
        port = info.host_port
        self.assertGreater(port, 0)
        peer = Peer(port, expected_host_type=self.host_name, init_payload=init_payload)
        self.peers.append(peer)
        self.assertTrue(self.poll_until(lambda: len(self.opened) > before))
        return peer, self.opened[-1]

    def test_registration_failure_keeps_self_visible_and_retries(self):
        """注册目录暂不可写时仍能列出自己，目录恢复后由主循环完成补写。"""
        self.host.destroy()
        with tempfile.TemporaryDirectory(prefix="临时目录 ", dir=_TEST_RUNTIME_DIR) as directory:
            os.environ["RAPIDLINK_RUNTIME_DIR"] = directory
            try:
                hosts_dir = Path(directory) / "hosts"
                hosts_dir.touch()
                self.assertTrue(self.host.init_external(
                    InitOptions(host_type=self.host_name, metadata=self.initial_meta),
                    on_wakeup=self.wake_event.set,
                ))
                info = self.host.host_info()
                self.assertEqual(self.host.list_hosts(), [info])
                status, _, body = local_http_request(info.host_port, "GET", "/.rapidlink/v1/hosts")
                self.assertEqual(status, 200)
                records = json.loads(body)["hosts"]
                self.assertEqual(len(records), 1)
                self.assertEqual(records[0]["hostPort"], info.host_port)
                self.assertEqual(base64.b64decode(records[0]["metadata"]), self.initial_meta)

                hosts_dir.unlink()
                record = hosts_dir / f"{os.getpid()}-{info.host_port}.json"
                self.assertTrue(self.poll_until(record.is_file, timeout=2.0))
                self.assertEqual(json.loads(record.read_bytes()), records[0])
            finally:
                self.host.destroy()
                os.environ["RAPIDLINK_RUNTIME_DIR"] = _TEST_RUNTIME_DIR

    def test_missing_registration_is_republished_on_discovery(self):
        """临时文件丢失后，HTTP 和宿主枚举都能恢复同一条记录。"""
        info = self.host.host_info()
        record = Path(_TEST_RUNTIME_DIR) / "hosts" / f"{os.getpid()}-{info.host_port}.json"
        expected = json.loads(record.read_bytes())
        record.unlink()
        _, _, body = local_http_request(info.host_port, "GET", "/.rapidlink/v1/hosts")
        self.assertEqual(json.loads(body)["hosts"], [expected])
        self.assertEqual(json.loads(record.read_bytes()), expected)
        record.unlink()
        self.assertEqual(self.host.list_hosts(), [info])
        self.assertEqual(json.loads(record.read_bytes()), expected)

    @unittest.skipUnless(os.name == "posix" and os.path.isdir("/dev/fd"), "POSIX 文件描述符")
    def test_registration_lock_is_close_on_exec(self):
        port = self.host.host_info().host_port
        record = Path(_TEST_RUNTIME_DIR) / "hosts" / f"{os.getpid()}-{port}.json"
        target = record.stat()
        descriptors = []
        for entry in os.listdir("/dev/fd"):
            if not entry.isdigit():
                continue
            fd = int(entry)
            try:
                current = os.fstat(fd)
            except OSError:
                continue  # 枚举目录本身打开的描述符已关闭
            if os.path.samestat(target, current):
                descriptors.append(fd)
        self.assertTrue(descriptors)
        for fd in descriptors:
            self.assertFalse(os.get_inheritable(fd))

    @unittest.skipUnless(os.name == "nt", "Windows 文件内容锁")
    def test_busy_content_lock_does_not_stall_http_discovery(self):
        import msvcrt

        info = self.host.host_info()
        record = Path(_TEST_RUNTIME_DIR) / "hosts" / f"{os.getpid()}-{info.host_port}.json"
        with record.open("r+b", buffering=0) as stream:
            stream.seek(0x7FFFFFF1)  # kWinContentLockOffset
            msvcrt.locking(stream.fileno(), msvcrt.LK_NBLCK, 1)
            try:
                status, _, body = local_http_request(info.host_port, "GET", "/.rapidlink/v1/hosts")
                self.assertEqual(status, 200)
                self.assertEqual([h["hostPort"] for h in json.loads(body)["hosts"]], [info.host_port])
            finally:
                msvcrt.locking(stream.fileno(), msvcrt.LK_UNLCK, 1)

    def test_file_registry_http_beacon_and_metadata(self):
        """验证本地文件锁宿主表、自身信息 host_info、宿主互发现 list_hosts 及 HTTP 信标（含 PNA 跨域头且零伪造连接）。"""
        self_info = self.host.host_info()
        self.assertIsNotNone(self_info)
        port = self_info.host_port
        pid = os.getpid()
        self.assertEqual(self_info.process_id, pid)
        self.assertEqual(self_info.host_type, self.host_name)
        self.assertEqual(self_info.metadata, self.initial_meta)

        host_file = Path(_TEST_RUNTIME_DIR) / "hosts" / f"{pid}-{port}.json"
        self.assertTrue(host_file.is_file(), f"Expected host lock file at {host_file}")

        # 1. 验证二进制 metadata（包含 0x00 与非 UTF-8 字节）在 JSON 中自动使用 base64 编码，且 list_hosts 精确还原
        raw_doc = json.loads(host_file.read_text(encoding="utf-8"))
        self.assertEqual(raw_doc["metadataEncoding"], "base64")
        self.assertEqual(base64.b64decode(raw_doc["metadata"]), self.initial_meta)

        live = self.host.list_hosts()
        self.assertEqual(len(live), 1)
        self.assertEqual(live[0].host_port, port)
        self.assertEqual(live[0].process_id, pid)
        self.assertEqual(live[0].host_type, self.host_name)
        self.assertEqual(live[0].metadata, self.initial_meta)

        # 3. 验证原生端口范围及同端口 HTTP 发现接口（绝不触发宿主 on_open）
        self.assertGreaterEqual(port, HOST_PORT_START)
        self.assertLessEqual(port, 65535)

        status, hdrs, body = local_http_request(port, "GET", "/.rapidlink/v1/hosts")
        self.assertEqual(status, 200)
        self.assertEqual(hdrs.get("access-control-allow-private-network"), "true")
        self.assertEqual(hdrs.get("access-control-allow-origin"), "*")
        hosts_doc = json.loads(body.decode("utf-8"))
        self.assertEqual(hosts_doc["magic"], "RAPIDLINK_V1")
        self.assertEqual(len(hosts_doc["hosts"]), 1)
        self.assertEqual(hosts_doc["hosts"][0]["hostPort"], port)
        self.assertEqual(hosts_doc["hosts"][0], raw_doc)

        # 验证 /.rapidlink/v1/info 返回当前端口宿主自身信息
        info_status, _, info_body = local_http_request(port, "GET", "/.rapidlink/v1/info")
        self.assertEqual(info_status, 200)
        info_doc = json.loads(info_body.decode("utf-8"))
        self.assertEqual(info_doc["host"]["hostPort"], port)
        self.assertEqual(info_doc["host"]["hostType"], self.host_name)
        self.assertEqual(info_doc["host"], raw_doc)
        self.assertEqual(info_doc["hosts"], [raw_doc])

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

        # 验证非发现路由不被 FHostManager 误拦截（默认未注册其他业务路由时返回 404）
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
        self.assertEqual(queried["metadata"], self.initial_meta)

        # 用户业务侧现可自由使用 flag=1 / flag=2 等低段位 flag，绝不被传输层拦截
        peer.send(pack_wire(MESSAGE_REQUEST, 79, flag=1, payload=b"user-flag-1"))
        self.assertTrue(self.poll_until(lambda: len(self.tasks) == 1))
        self.assertEqual(self.tasks[0][1].flag, 1)
        self.assertEqual(self.tasks[0][1].payload, b"user-flag-1")

    def test_destroy_clears_host_info(self):
        self.host.destroy()
        self.assertIsNone(self.host.host_info())

    def test_task_roundtrip_async_sync_and_nested_sync(self):
        """验证入站请求回复、task_async、task_sync、嵌套同步等待及 is_in_sync_wait 状态。"""
        peer, client_id = self.connect_peer()

        def echo_hook(cid, env):
            if env.flag == 0xFEDCBA98:
                self.assertTrue(self.host.reply(ReplyOptions(cid, env.id, payload=env.payload)))

        self.on_task_hook = echo_hook
        raw_payload = bytes(range(128)) + b"\x00ok\xff"
        valid_req = pack_wire(MESSAGE_REQUEST, 11, flag=0xFEDCBA98, payload=raw_payload, ctrl=int(EnvelopeCtrl.EXPECT_REPLY))
        bad_len = bytearray(valid_req)
        bad_len[44:48] = struct.pack("<I", 1)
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

    def run_sync_exchange(self, respond, invoke):
        """客户端脚本失败时关闭测试连接，让无业务超时的宿主同步等待可以退出。"""
        errors = []

        def worker():
            try:
                respond()
            except Exception as exc:
                errors.append(exc)
                for peer in self.peers:
                    peer.close()

        thread = threading.Thread(target=worker)
        thread.start()
        result = invoke()
        thread.join(4)
        self.assertFalse(thread.is_alive())
        if errors:
            raise errors[0]
        return result

    def sync_barrier(self, peer):
        """同一连接上的控制请求应能越过延期业务，回复证明前序帧已送达宿主。"""
        peer.send(pack_wire(MESSAGE_REQUEST, 9001, FLAG_QUERY_HOST_INFO, b"{}", ctrl=EnvelopeCtrl.EXPECT_REPLY))
        self.assertEqual(unpack_wire(peer.receive())["id"], 9001)

    def test_http_wheel_intermediate_upload_keeps_replies(self):
        """中间批次直接确认，保留已排队的回复和仍在等待的请求。"""
        _, client = self.connect_peer()
        port = self.host.host_info().host_port
        route = "/.rapidlink/v1/wheel"
        headers = {"X-RapidLink-Client-Id": str(client)}

        def upload_more(task_id):
            body = pack_wire(MESSAGE_REQUEST, task_id, ctrl=EnvelopeCtrl.EXPECT_REPLY)
            status, _, data = local_http_request(port, "POST", route + "?more=1", headers, body)
            self.assertEqual((status, data), (204, b""))

        def poll_reply():
            status, _, data = local_http_request(port, "POST", route, headers, b"")
            self.assertEqual(status, 200)
            reply = unpack_wire(data)
            return reply["id"], reply["payload"]

        upload_more(101)
        self.assertTrue(self.poll_until(lambda: len(self.tasks) == 1))
        self.assertTrue(self.host.reply(ReplyOptions(client, 101, b"first")))
        upload_more(103)
        self.assertTrue(self.poll_until(lambda: len(self.tasks) == 2))
        self.assertEqual(poll_reply(), (101, b"first"))
        self.assertTrue(self.host.reply(ReplyOptions(client, 103, b"second")))
        self.assertEqual(poll_reply(), (103, b"second"))

    def test_http_wheel_matches_request_sequence(self):
        """同 ID 的两个普通请求分轮返回，首帧回复不能结束另一个序号的 XHR 等待。"""
        _, client = self.connect_peer()
        port = self.host.host_info().host_port

        def post(body):
            status, _, data = local_http_request(port, "POST", "/.rapidlink/v1/wheel",
                                                 {"X-RapidLink-Client-Id": str(client)}, body)
            self.assertEqual(status, 200)
            return unpack_wire(data)

        def respond():
            batch = b"".join(pack_wire(MESSAGE_REQUEST, 101, seq=seq, ctrl=EnvelopeCtrl.EXPECT_REPLY)
                             for seq in (0, 3))
            self.assertEqual(post(batch)["seq"], 0)

        def invoke():
            self.assertTrue(self.poll_until(lambda: len(self.tasks) == 2))
            self.assertTrue(self.host.reply(ReplyOptions(client, 101, b"first")))

        self.run_sync_exchange(respond, invoke)
        self.assertTrue(self.host.reply(ReplyOptions(client, 101, b"second", seq=3)))
        reply = post(b"")
        self.assertEqual((reply["seq"], reply["payload"]), (3, b"second"))

    def test_idle_host_does_not_wake_periodically(self):
        """没有通道或任务时，跨过多个旧轮询周期也不应唤醒外部主循环。"""
        self.assertFalse(self.wake_event.wait(0.05))
        self.assertFalse(self.host.poll())

    def test_higher_offer_then_supported_client_hello(self):
        """忽略高版本首包，在同一连接收到低版本补发后只打开一次。"""
        peer = Peer(self.host.host_info().host_port, offer_version=ENVELOPE_VERSION + 1)
        self.peers.append(peer)
        self.assertTrue(self.poll_until(lambda: bool(self.opened)))
        client = self.opened[0]
        self.assertEqual(self.host.client_info(client).envelope_proto_version, ENVELOPE_VERSION)
        peer.send(pack_wire(MESSAGE_REQUEST, 0, FLAG_INIT_CLIENT, INIT_CLIENT_PAYLOAD))
        peer.send(pack_wire(MESSAGE_REQUEST, 37, 6001, b"ready"))
        self.assertTrue(self.poll_until(lambda: bool(self.tasks)))
        self.assertEqual(self.opened, [client])
        self.assertEqual(self.tasks[0][1].payload, b"ready")
        self.assertTrue(self.host.task(TaskOptions(client, 6002, b"ok")))
        reply = unpack_wire(peer.receive())
        self.assertEqual((reply["version"], reply["flag"], reply["payload"]), (ENVELOPE_VERSION, 6002, b"ok"))

    def create_fast_channel(self, peer):
        peer.send(pack_wire(MESSAGE_REQUEST, 101, FLAG_CREATE_FAST_CHANNEL, EMPTY_JSON_PAYLOAD, ctrl=EnvelopeCtrl.EXPECT_REPLY))
        done = threading.Event()
        payload = {}

        def read_reply():
            reply = unpack_wire(peer.receive())
            self.assertEqual((reply["type"], reply["id"]), (MESSAGE_RESPONSE, 101))
            payload.update(json.loads(reply["payload"]))
            done.set()

        self.assertTrue(self.run_sync_exchange(read_reply, lambda: self.poll_until(done.is_set)))
        self.assertEqual(payload["stateCode"], 0)
        self.assertTrue(payload["channelName"])
        return payload["channelName"]

    def test_create_fast_channel_with_empty_object(self):
        """当前原生握手无需协商回复槽通知能力。"""
        peer, _ = self.connect_peer()
        self.create_fast_channel(peer)

    @unittest.skipUnless(os.name == "posix" and sys.version_info >= (3, 8), "requires POSIX shared memory")
    def test_fast_channel_preserves_occupied_mapping(self):
        """PID 复用时，已占用的通道名不能导致升级失败或覆盖原映射。"""
        from multiprocessing.shared_memory import SharedMemory

        peer, client = self.connect_peer()
        name = f"rpl.shm.{os.getpid()}.{client}"
        try:
            occupied = SharedMemory(name=name, create=True, size=16)
        except FileExistsError:
            # 上次进程异常退出时可能已有同名映射，不能接管或删除。
            self.assertNotEqual(self.create_fast_channel(peer), "/" + name)
            return
        try:
            occupied.buf[0] = 0x5A
            channel = self.create_fast_channel(peer)
            self.assertNotEqual(channel, "/" + name)
            self.assertEqual(occupied.buf[0], 0x5A)
        finally:
            occupied.close()
            occupied.unlink()

    def test_control_reply_echoes_sequence(self):
        """内部控制请求与业务请求使用相同的回复键。"""
        peer, _ = self.connect_peer()
        peer.send(pack_wire(MESSAGE_REQUEST, 101, FLAG_QUERY_HOST_INFO, b"{}", seq=7, ctrl=EnvelopeCtrl.EXPECT_REPLY))
        received = threading.Event()

        def read_reply():
            reply = unpack_wire(peer.receive())
            self.assertEqual((reply["type"], reply["id"], reply["seq"]), (MESSAGE_RESPONSE, 101, 7))
            received.set()

        self.assertTrue(self.run_sync_exchange(read_reply, lambda: self.poll_until(received.is_set)))

    def test_sync_depth_limit_and_recovery(self):
        """第 65 层在发包前失败，前 64 层仍能正常逐层回复和退栈。"""
        peer, cid = self.connect_peer(b'{"protocol":"rapidlink","version":1,"syncFlag":true}')
        sync = EnvelopeCtrl.EXPECT_REPLY | WIRE_SYNC
        limit = 64
        refused = []

        def handle(client, env):
            inner = self.host.task_sync(TaskOptions(client, 9100))
            if inner is None:
                refused.append(env.id)
            self.host.reply(ReplyOptions(client, env.id, inner.payload if inner else b"limit"))

        self.on_task_hook = handle

        def respond():
            stack = []
            for depth in range(limit):
                request = unpack_wire(peer.receive())
                self.assertEqual(request["type"], MESSAGE_REQUEST)
                if not depth:
                    chain = request["causality_id"]
                    self.assertNotEqual(chain, 0)
                self.assertEqual(request["causality_id"], chain)
                self.assertEqual(request["reserved"], 0)
                reverse_id = 2 * depth + 1
                stack.append((request["id"], reverse_id))
                peer.send(pack_wire(MESSAGE_REQUEST, reverse_id, ctrl=sync, causality_id=chain))
            for task_id, reverse_id in reversed(stack):
                reply = unpack_wire(peer.receive())
                self.assertEqual((reply["type"], reply["id"], reply["payload"]),
                                 (MESSAGE_RESPONSE, reverse_id, b"limit"))
                self.assertEqual(reply["causality_id"], chain)
                peer.send(pack_wire(MESSAGE_RESPONSE, task_id, payload=reply["payload"], causality_id=chain))
            followup = unpack_wire(peer.receive())
            self.assertNotIn(followup["causality_id"], [0, chain])
            peer.send(pack_wire(MESSAGE_RESPONSE, followup["id"], payload=b"ok", causality_id=followup["causality_id"]))

        def invoke():
            result = self.host.task_sync(TaskOptions(cid, 9100))
            followup = self.host.task_sync(TaskOptions(cid, 9101))
            return result.payload, followup.payload

        self.assertEqual(self.run_sync_exchange(respond, invoke), (b"limit", b"ok"))
        self.assertEqual(refused, [2 * limit - 1])
        self.assertFalse(self.host.is_in_sync_wait())

    def test_sync_flag_admission_cancel_and_legacy_peer(self):
        """同一连接在同步等待中收到异步请求、取消、单向消息和真正的同步反调。"""
        peer, cid = self.connect_peer(b'{"protocol":"rapidlink","version":1,"syncFlag":true}')
        legacy, old_id = self.connect_peer()
        self.assertIs(peer.sync_flag, True)
        expect = EnvelopeCtrl.EXPECT_REPLY
        sync = expect | WIRE_SYNC
        trace = []

        def handle(client, env):
            trace.append((env.id, env.ctrl, self.host.is_in_sync_wait()))
            if env.ctrl & expect:
                self.host.reply(ReplyOptions(client, env.id, env.payload))

        self.on_task_hook = handle

        def respond():
            outer = unpack_wire(peer.receive())
            self.assertEqual(outer["ctrl"], sync)
            chain = outer["causality_id"]
            self.assertNotEqual(chain, 0)
            # 相同连接和任务键，独立同步链必须在执行前被拒绝，不能吃掉真正的回调。
            for other in (chain ^ (1 << 63), 0):
                peer.send(pack_wire(MESSAGE_REQUEST, 107, ctrl=sync, causality_id=other))
                busy = unpack_wire(peer.receive())
                self.assertEqual((busy["type"], busy["ctrl"], busy["id"], busy["causality_id"], busy["payload"]),
                                 (MESSAGE_RESPONSE, EnvelopeCtrl.ERROR, 107, other, b"Busy"))
            peer.send(pack_wire(MESSAGE_REQUEST, 101, ctrl=expect, payload=b"later", causality_id=0xfedcba9876543210))
            peer.send(pack_wire(MESSAGE_REQUEST, 103, ctrl=expect))
            peer.send(pack_wire(MESSAGE_CANCEL, 103))
            peer.send(pack_wire(MESSAGE_REQUEST, 105))
            peer.send(pack_wire(MESSAGE_REQUEST, 107, ctrl=sync, causality_id=chain))
            reverse = unpack_wire(peer.receive())
            self.assertEqual((reverse["id"], reverse["ctrl"], reverse["causality_id"]), (107, 0, chain))
            peer.send(pack_wire(MESSAGE_RESPONSE, outer["id"], causality_id=chain))

            old = unpack_wire(legacy.receive())
            self.assertEqual(old["ctrl"], expect)
            legacy.send(pack_wire(MESSAGE_REQUEST, 109, ctrl=expect))
            self.assertEqual(unpack_wire(legacy.receive())["id"], 109)
            legacy.send(pack_wire(MESSAGE_RESPONSE, old["id"]))

        def invoke():
            self.assertIsNotNone(self.host.task_sync(TaskOptions(cid, 9100)))
            return self.host.task_sync(TaskOptions(old_id, 9101))

        self.assertIsNotNone(self.run_sync_exchange(respond, invoke))
        self.assertEqual(trace, [(105, 0, True), (107, expect, True), (109, expect, True)])
        self.assertTrue(self.poll_until(lambda: len(trace) == 4))
        self.assertEqual(trace[-1], (101, expect, False))
        later = unpack_wire(peer.receive())
        self.assertEqual((later["id"], later["payload"], later["causality_id"]), (101, b"later", 0xfedcba9876543210))

    def test_sync_chain_returns_through_another_client(self):
        """等待 X 时，同链 Y 可以同步步进，异链、单向帧及错误连接的回复不能借此进入。"""
        hello = b'{"protocol":"rapidlink","version":1,"syncFlag":true}'
        x, xid = self.connect_peer(hello)
        y, yid = self.connect_peer(hello)
        sync = WIRE_SYNC | EnvelopeCtrl.EXPECT_REPLY
        trace = []

        def stream(cid, env):
            trace.append((cid, env.id, env.seq, self.host.is_in_sync_wait()))
            if env.ctrl & EnvelopeCtrl.EXPECT_REPLY:
                self.host.reply(ReplyOptions(cid, env.id, b"step", env.seq))

        self.host.on_stream(stream)

        def respond():
            root = unpack_wire(x.receive())
            chain = root["causality_id"]
            self.assertNotEqual(chain, 0)
            # Y 不能替 X 结束等待。无关流的单向 OPEN 即便带相同 CID，也要延期。
            y.send(pack_wire(MESSAGE_RESPONSE, root["id"], payload=b"wrong", causality_id=chain))
            for stream_id in (201, 203):
                y.send(pack_wire(MESSAGE_STREAM, stream_id, ctrl=EnvelopeCtrl.OPEN, seq=1, causality_id=chain))
            y.send(pack_wire(MESSAGE_STREAM, 201, ctrl=sync, seq=3, causality_id=chain ^ 1))
            busy = unpack_wire(y.receive())
            self.assertEqual((busy["ctrl"], busy["payload"], busy["causality_id"]),
                             (EnvelopeCtrl.ERROR, b"Busy", chain ^ 1))
            y.send(pack_wire(MESSAGE_STREAM, 203, ctrl=sync, seq=3, causality_id=chain))
            step = unpack_wire(y.receive())
            self.assertEqual((step["type"], step["id"], step["seq"], step["payload"], step["causality_id"]),
                             (MESSAGE_RESPONSE, 203, 3, b"step", chain))
            x.send(pack_wire(MESSAGE_RESPONSE, root["id"], payload=b"ok", causality_id=chain))

        reply = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(xid, 9100)))
        self.assertEqual(reply.payload, b"ok")
        self.assertEqual(trace, [(yid, 203, 1, True), (yid, 203, 3, True)])
        self.assertTrue(self.poll_until(lambda: len(trace) == 3))
        self.assertEqual(trace[-1], (yid, 201, 1, False))

    def test_sync_flag_send_modes(self):
        """入口自动决定 ctrl，流和事件的同步步骤也带 Sync。"""
        peer, cid = self.connect_peer(b'{"protocol":"rapidlink","version":1,"syncFlag":true}')
        self.host.task(TaskOptions(cid, 1))
        self.assertEqual(unpack_wire(peer.receive())["ctrl"], 0)
        async_id = self.host.task_async(TaskOptions(cid, 2))
        self.assertEqual(unpack_wire(peer.receive())["ctrl"], EnvelopeCtrl.EXPECT_REPLY)
        peer.send(pack_wire(MESSAGE_RESPONSE, async_id))
        peer.send(pack_wire(MESSAGE_EVENT, 901, flag=333, ctrl=EnvelopeCtrl.OPEN, seq=1))
        self.assertTrue(self.poll_until(lambda: self.host.event_count(333) == 1))

        def respond():
            for kind, extra in [(MESSAGE_STREAM, EnvelopeCtrl.OPEN), (MESSAGE_EVENT, 0)]:
                msg = unpack_wire(peer.receive())
                self.assertEqual(msg["type"], kind)
                self.assertEqual(msg["ctrl"], extra | EnvelopeCtrl.EXPECT_REPLY | WIRE_SYNC)
                peer.send(pack_wire(MESSAGE_RESPONSE, msg["id"], seq=msg["seq"]))

        def invoke():
            stream = self.host.stream_sync(StreamOptions(client_id=cid, flag=500, stream_type=StreamType.OPEN))
            self.assertIsNotNone(stream)
            return self.host.event_sync(EventOptions(client_id=cid, event_id=901))

        self.assertIsNotNone(self.run_sync_exchange(respond, invoke))

    def test_sync_nested_client_restore_and_deferred_fifo(self):
        """A → B → A 逐层恢复，其他连接的旧任务不会被后续同步调用提前释放。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        c, _ = self.connect_peer()
        trace = []

        def handle(cid, env):
            trace.append((env.id, self.host.is_in_sync_wait()))
            if env.id in (11, 13):
                target = bid if env.id == 11 else aid
                inner = self.host.task_sync(TaskOptions(target, 9100 + env.id))
                if inner:
                    self.host.reply(ReplyOptions(cid, env.id, inner.payload))

        self.on_task_hook = handle

        def respond():
            outer = unpack_wire(a.receive())
            b.send(pack_wire(MESSAGE_REQUEST, 101))
            self.sync_barrier(b)
            a.send(pack_wire(MESSAGE_REQUEST, 11, ctrl=EnvelopeCtrl.EXPECT_REPLY))
            middle = unpack_wire(b.receive())
            c.send(pack_wire(MESSAGE_REQUEST, 103))
            self.sync_barrier(c)
            b.send(pack_wire(MESSAGE_REQUEST, 13, ctrl=EnvelopeCtrl.EXPECT_REPLY))
            inner = unpack_wire(a.receive())
            a.send(pack_wire(MESSAGE_REQUEST, 15))
            a.send(pack_wire(MESSAGE_RESPONSE, inner["id"], payload=b"nested"))
            self.assertEqual(unpack_wire(b.receive())["payload"], b"nested")
            b.send(pack_wire(MESSAGE_REQUEST, 17))
            b.send(pack_wire(MESSAGE_RESPONSE, middle["id"], payload=b"nested"))
            self.assertEqual(unpack_wire(a.receive())["payload"], b"nested")
            a.send(pack_wire(MESSAGE_REQUEST, 19))
            a.send(pack_wire(MESSAGE_RESPONSE, outer["id"], payload=b"outer"))
            a.send(pack_wire(MESSAGE_REQUEST, 105))
            next_call = unpack_wire(b.receive())
            b.send(pack_wire(MESSAGE_RESPONSE, next_call["id"], payload=b"next"))

        def invoke():
            first = self.host.task_sync(TaskOptions(aid, 9100))
            second = self.host.task_sync(TaskOptions(bid, 9200))
            return first.payload, second.payload

        self.assertEqual(self.run_sync_exchange(respond, invoke), (b"outer", b"next"))
        self.assertEqual(trace, [(i, True) for i in (11, 13, 15, 17, 19)])
        self.assertTrue(self.poll_until(lambda: len(trace) == 8))
        self.assertEqual(trace[5:], [(i, False) for i in (101, 103, 105)])

    def test_sync_stops_at_reply(self):
        """收到当前回执后，同一连接后续请求也要等正常派发。"""
        peer, cid = self.connect_peer()
        sending = threading.Event()
        sent = threading.Event()
        trace = []

        def handle(_, env):
            trace.append((env.id, self.host.is_in_sync_wait()))
            if env.id == 401:
                sending.set()
                sent.wait(2)

        self.on_task_hook = handle

        def respond():
            outer = unpack_wire(peer.receive())
            peer.send(pack_wire(MESSAGE_REQUEST, 401))
            self.assertTrue(sending.wait(2))
            peer.send(pack_wire(MESSAGE_RESPONSE, outer["id"], payload=b"done"))
            peer.send(pack_wire(MESSAGE_REQUEST, 403))
            sent.set()

        reply = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(cid, 9250)))
        self.assertEqual(reply.payload, b"done")
        self.assertEqual(trace, [(401, True)])
        self.assertTrue(self.poll_until(lambda: len(trace) == 2))
        self.assertEqual(trace[-1], (403, False))

    def test_disconnect_settles_before_close_after_sync(self):
        """同步断连先退栈，再交付已匹配的回复、失败和订阅结束，最后通知关闭。"""
        a, aid = self.connect_peer()
        info = self.host.client_info(aid)
        a.send(pack_wire(MESSAGE_EVENT, 301, flag=9660, ctrl=EnvelopeCtrl.OPEN, seq=1))
        self.assertTrue(self.poll_until(lambda: self.host.event_count(9660) == 1))
        trace = []

        def record(stage, client):
            trace.append((stage, self.host.is_in_sync_wait(), self.host.client_info(client),
                          self.host.task(TaskOptions(client, 9310)), self.host.list_clients()))

        self.host.on_event(lambda client, env: record("end", client) if env.ctrl & EnvelopeCtrl.END else None)
        self.host.on_close(lambda client: record("close", client))
        for flag in (9306, 9307):
            def complete(client, reply, tag=flag):
                record((tag, reply and reply.payload), client)
            self.assertTrue(self.host.task_async(TaskOptions(aid, flag), complete))

        def respond():
            matched = unpack_wire(a.receive())
            self.assertEqual(unpack_wire(a.receive())["flag"], 9307)
            self.assertEqual(unpack_wire(a.receive())["flag"], 9308)
            a.send(pack_wire(MESSAGE_RESPONSE, matched["id"], payload=b"ok"))
            self.sync_barrier(a)
            a.close()

        reply = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(aid, 9308)))
        self.assertIsNone(reply)
        self.assertEqual(trace, [])
        self.assertEqual(self.host.list_clients(), [])
        self.assertEqual(self.host.client_info(aid), info)
        self.assertTrue(self.poll_until(lambda: aid in self.closed))
        self.host.poll()
        self.assertEqual(trace, [(stage, False, info, 0, []) for stage in
                                 [(9306, b"ok"), (9307, None), "end", "close"]])
        self.assertIsNone(self.host.client_info(aid))
        self.assertEqual(self.closed, [aid])

    def test_sync_cancel_disconnect_and_stream_order(self):
        """延期任务可取消、断连可清理，相邻两次同步调用不能颠倒同一条流。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        c, cid = self.connect_peer()
        old = []
        self.host.task_async(TaskOptions(bid, 9301), lambda _, rep: old.append(rep.payload))
        async_req = unpack_wire(b.receive())

        def respond():
            first = unpack_wire(a.receive())
            self.assertEqual(old, [])
            b.send(pack_wire(MESSAGE_RESPONSE, async_req["id"], payload=b"older"))
            self.sync_barrier(b)
            self.assertEqual(old, [])
            b.send(pack_wire(MESSAGE_REQUEST, 101, ctrl=EnvelopeCtrl.EXPECT_REPLY))
            b.send(pack_wire(MESSAGE_REQUEST, 103))
            b.send(pack_wire(MESSAGE_STREAM, 105, ctrl=EnvelopeCtrl.OPEN, seq=1))
            self.sync_barrier(b)
            b.send(pack_wire(MESSAGE_CANCEL, 101))
            self.sync_barrier(b)
            c.send(pack_wire(MESSAGE_REQUEST, 107))
            self.sync_barrier(c)
            self.assertTrue(self.host.close_client(cid))
            self.sync_barrier(b)
            self.assertNotIn(cid, self.closed)
            a.send(pack_wire(MESSAGE_RESPONSE, first["id"]))
            second = unpack_wire(b.receive())
            b.send(pack_wire(MESSAGE_STREAM, 105, ctrl=EnvelopeCtrl.END, seq=3))
            b.send(pack_wire(MESSAGE_CANCEL, second["id"]))

        def invoke():
            return self.host.task_sync(TaskOptions(aid, 9302)), self.host.task_sync(TaskOptions(bid, 9303))

        first, second = self.run_sync_exchange(respond, invoke)
        self.assertIsNotNone(first)
        self.assertIsNone(second)
        self.assertEqual((self.tasks, self.streams, old), ([], [], []))
        self.assertTrue(self.poll_until(lambda: cid in self.closed and len(self.streams) == 2))
        self.assertEqual([e.id for _, e in self.tasks], [103])
        self.assertEqual([e.seq for _, e in self.streams], [1, 3])
        self.assertEqual(old, [b"older"])

    def test_sync_stream_step_replays_only_its_own_open(self):
        """B 在回调中同步发送流帧时，先派发同流的 OPEN，其他流仍然延期。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()

        def stream(cid, env):
            if env.ctrl & EnvelopeCtrl.EXPECT_REPLY:
                self.host.reply(ReplyOptions(cid, env.id, b"step", env.seq))

        self.host.on_stream(stream)

        def respond():
            first = unpack_wire(a.receive())
            for stream_id in (201, 203):
                b.send(pack_wire(MESSAGE_STREAM, stream_id, ctrl=EnvelopeCtrl.OPEN, seq=1))
            self.sync_barrier(b)
            a.send(pack_wire(MESSAGE_RESPONSE, first["id"]))
            second = unpack_wire(b.receive())
            b.send(pack_wire(MESSAGE_STREAM, 203, ctrl=EnvelopeCtrl.EXPECT_REPLY, seq=3))
            step = unpack_wire(b.receive())
            self.assertEqual((step["id"], step["seq"], step["payload"]), (203, 3, b"step"))
            b.send(pack_wire(MESSAGE_RESPONSE, second["id"]))

        def invoke():
            self.host.task_sync(TaskOptions(aid, 9351))
            return self.host.task_sync(TaskOptions(bid, 9352))

        self.assertIsNotNone(self.run_sync_exchange(respond, invoke))
        self.assertEqual([(e.id, e.seq) for _, e in self.streams], [(203, 1), (203, 3)])
        self.assertTrue(self.poll_until(lambda: len(self.streams) == 3))
        self.assertEqual(self.streams[-1][1].id, 201)

    def test_sync_inner_disconnect_and_async_continuation(self):
        """内层断连后恢复 A，未当场回复的反向请求先回错，延期回调不能二次回包。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        results = []

        def handle(cid, env):
            results.append(self.host.task_sync(TaskOptions(bid, 9401)))

            def resume(_, rep):
                results.append((rep.payload, self.host.is_in_sync_wait(),
                                self.host.reply(ReplyOptions(cid, env.id, rep.payload))))

            self.host.task_async(TaskOptions(aid, 9402), resume)

        self.on_task_hook = handle

        def respond():
            outer = unpack_wire(a.receive())
            a.send(pack_wire(MESSAGE_REQUEST, 301, ctrl=EnvelopeCtrl.EXPECT_REPLY))
            self.assertEqual(unpack_wire(b.receive())["flag"], 9401)
            b.close()
            error = unpack_wire(a.receive())
            self.assertEqual((error["type"], error["id"]), (MESSAGE_RESPONSE, 301))
            self.assertTrue(error["ctrl"] & EnvelopeCtrl.ERROR)
            self.assertIn(b"reply synchronously", error["payload"])
            a.send(pack_wire(MESSAGE_RESPONSE, outer["id"], payload=b"done"))

        reply = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(aid, 9400)))
        self.assertEqual(results, [None])
        self.assertEqual(reply.payload, b"done")
        self.assertFalse(self.host.is_in_sync_wait())
        self.host.poll()
        child = unpack_wire(a.receive())
        self.assertEqual(child["flag"], 9402)
        a.send(pack_wire(MESSAGE_RESPONSE, child["id"], payload=b"resumed"))
        self.assertTrue(self.poll_until(lambda: len(results) == 2))
        self.assertEqual(results[1], (b"resumed", False, False))

    def test_async_replies_during_nested_sync(self):
        """A 返回后才发送异步 C。C 的回调可同步调用 B，B 的异步回调不能嵌入。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        c, cid = self.connect_peer()
        trace = []
        main = threading.get_ident()

        def record(value):
            trace.append((value, self.host.is_in_sync_wait(), threading.get_ident()))

        def finish(_, reply):
            record(reply.payload)
            record(self.host.task_sync(TaskOptions(bid, 9503)).payload)

        def handle(_, env):
            record(env.id)
            if env.id == 101:
                self.host.task_async(TaskOptions(cid, 9502), finish)

        self.on_task_hook = handle
        self.assertTrue(self.host.task_async(TaskOptions(bid, 9501), lambda _, r: record(r.payload)))
        first = unpack_wire(b.receive())

        def respond():
            outer = unpack_wire(a.receive())
            a.send(pack_wire(MESSAGE_REQUEST, 101))
            # 留在等待栈中时，异步 C 仍在宿主队列里。
            self.sync_barrier(a)
            self.assertEqual(trace, [(101, True, main)])
            a.send(pack_wire(MESSAGE_RESPONSE, outer["id"], payload=b"A"))

        result = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(aid, 9500)))
        record(result.payload)
        self.assertEqual(trace, [(101, True, main), (b"A", False, main)])

        def deferred():
            second = unpack_wire(c.receive())
            self.assertEqual(second["flag"], 9502)
            c.send(pack_wire(MESSAGE_REQUEST, 103))
            c.send(pack_wire(MESSAGE_RESPONSE, second["id"], payload=b"C"))
            inner = unpack_wire(b.receive())
            self.assertEqual(inner["flag"], 9503)
            b.send(pack_wire(MESSAGE_RESPONSE, first["id"], payload=b"B-async"))
            b.send(pack_wire(MESSAGE_REQUEST, 105))
            b.send(pack_wire(MESSAGE_RESPONSE, inner["id"], payload=b"B-sync"))

        self.assertTrue(self.run_sync_exchange(deferred, lambda: self.poll_until(lambda: len(trace) == 7)))
        self.assertEqual(trace, [(x, x in (101, 105), main) for x in
                                 (101, b"A", 103, b"C", 105, b"B-sync", b"B-async")])

    def test_resume_one_way_before_query(self):
        """B 运行期间 A 先单向改色再查询。查询可在 B 返回前或返回后到达。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        color = []
        resumed = threading.Event()

        def handle(client, env):
            if env.id == 201:
                self.host.task_sync(TaskOptions(bid, 9511))
                resumed.set()
            elif env.id == 203:
                color.append(env.payload)
            elif env.id == 205:
                self.host.reply(ReplyOptions(client, env.id, color[-1]))

        self.on_task_hook = handle
        for late in (False, True):
            with self.subTest(late=late):
                color[:] = [b"gray"]
                resumed.clear()

                def respond():
                    outer = unpack_wire(a.receive())
                    a.send(pack_wire(MESSAGE_REQUEST, 201))
                    child = unpack_wire(b.receive())
                    a.send(pack_wire(MESSAGE_REQUEST, 203, payload=b"red"))
                    query = pack_wire(MESSAGE_REQUEST, 205, ctrl=EnvelopeCtrl.EXPECT_REPLY)
                    if not late:
                        a.send(query)
                    self.sync_barrier(a)
                    b.send(pack_wire(MESSAGE_RESPONSE, child["id"]))
                    if late:
                        self.assertTrue(resumed.wait(2))
                        a.send(query)
                    result = unpack_wire(a.receive())
                    a.send(pack_wire(MESSAGE_RESPONSE, outer["id"], payload=result["payload"]))

                reply = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(aid, 9510)))
                self.assertEqual(reply.payload, b"red")
                self.assertEqual(color, [b"gray", b"red"])

    def test_early_reply_replays_prefix_with_nested_child(self):
        """A 提前回复前的第一条延期任务触发 C。先完成 C，再处理 A 剩余前序任务和回复。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        c, cid = self.connect_peer()
        trace = []

        def handle(_, env):
            trace.append(env.id)
            if env.id == 211:
                self.host.task_sync(TaskOptions(bid, 9521))
                trace.append("B")
            elif env.id == 213:
                self.host.task_sync(TaskOptions(cid, 9522))
                trace.append("C")

        self.on_task_hook = handle
        self.host.on_stream(lambda _, env: trace.append(("stream", env.seq)))
        self.host.on_event(lambda _, env: trace.append(("event", env.id)))

        def respond():
            outer = unpack_wire(a.receive())
            a.send(pack_wire(MESSAGE_REQUEST, 211))
            child = unpack_wire(b.receive())
            a.send(pack_wire(MESSAGE_REQUEST, 213))
            a.send(pack_wire(MESSAGE_STREAM, 215, ctrl=EnvelopeCtrl.OPEN, seq=1))
            a.send(pack_wire(MESSAGE_EVENT, 217, flag=9523, ctrl=EnvelopeCtrl.OPEN, seq=1))
            a.send(pack_wire(MESSAGE_REQUEST, 219))
            a.send(pack_wire(MESSAGE_RESPONSE, outer["id"], payload=b"A"))
            a.send(pack_wire(MESSAGE_REQUEST, 221))
            self.sync_barrier(a)
            b.send(pack_wire(MESSAGE_RESPONSE, child["id"]))
            nested = unpack_wire(c.receive())
            self.sync_barrier(a)
            self.assertEqual(trace, [211, "B", 213])
            c.send(pack_wire(MESSAGE_REQUEST, 223))
            c.send(pack_wire(MESSAGE_RESPONSE, nested["id"]))

        reply = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(aid, 9520)))
        trace.append(reply.payload)
        self.assertTrue(self.poll_until(lambda: 221 in trace))
        self.assertEqual(trace, [211, "B", 213, 223, "C", ("stream", 1), ("event", 217), 219, b"A", 221])

    def test_early_replies_same_client_reentry_and_cancel(self):
        """A1 → B → A2 中 A1、B 都提前回复，取消只移除指定写入，回复后的业务留到退栈后。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        trace = []

        def handle(_, env):
            trace.append(env.id)
            if env.id == 301:
                trace.append(self.host.task_sync(TaskOptions(bid, 9531)).payload)
            elif env.id == 309:
                trace.append(self.host.task_sync(TaskOptions(aid, 9532)).payload)

        self.on_task_hook = handle

        def respond():
            outer = unpack_wire(a.receive())
            a.send(pack_wire(MESSAGE_REQUEST, 301))
            middle = unpack_wire(b.receive())
            a.send(pack_wire(MESSAGE_REQUEST, 303))
            a.send(pack_wire(MESSAGE_REQUEST, 305))
            a.send(pack_wire(MESSAGE_RESPONSE, outer["id"], ctrl=EnvelopeCtrl.ERROR, payload=b"A1"))
            a.send(pack_wire(MESSAGE_REQUEST, 307))
            a.send(pack_wire(MESSAGE_CANCEL, 305))
            self.sync_barrier(a)
            b.send(pack_wire(MESSAGE_REQUEST, 309))
            inner = unpack_wire(a.receive())
            b.send(pack_wire(MESSAGE_REQUEST, 311))
            b.send(pack_wire(MESSAGE_RESPONSE, middle["id"], payload=b"B"))
            b.send(pack_wire(MESSAGE_REQUEST, 313))
            self.sync_barrier(b)
            a.send(pack_wire(MESSAGE_REQUEST, 315))
            a.send(pack_wire(MESSAGE_RESPONSE, inner["id"], payload=b"A2"))

        reply = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(aid, 9530)))
        self.assertEqual((reply.ctrl, reply.payload), (EnvelopeCtrl.ERROR, b"A1"))
        self.assertEqual(trace, [301, 309, 315, b"A2", 311, b"B", 303])
        self.assertTrue(self.poll_until(lambda: len(trace) == 9))
        self.assertEqual(trace[-2:], [307, 313])
        self.assertEqual(self.replies, [])

    def test_async_event_early_reply_and_nested_sync(self):
        """异步事件、任务和单向消息直接发送，异步等待期间各连接的业务均可执行。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        c, cid = self.connect_peer()
        a.send(pack_wire(MESSAGE_EVENT, 301, flag=9600, ctrl=EnvelopeCtrl.OPEN, seq=1))
        self.assertTrue(self.poll_until(lambda: self.host.event_count(9600) == 1))
        trace = []

        def record(value):
            trace.append((value, self.host.is_in_sync_wait()))

        def handle(_, env):
            record(env.id)
            if env.id == 303:
                self.host.task_async(TaskOptions(bid, 9601), lambda _, r: record(r.payload))
            elif env.id == 305:
                record(self.host.task_sync(TaskOptions(aid, 9602)).payload)

        self.on_task_hook = handle
        self.assertTrue(self.host.event_async(EventOptions(aid, 301), lambda _, r: record(r.payload)))
        self.assertTrue(self.host.task(TaskOptions(cid, 9603, b"one-way")))
        last = self.host.task_async(TaskOptions(cid, 9604))

        def respond():
            outer = unpack_wire(a.receive())
            self.assertEqual(unpack_wire(c.receive())["payload"], b"one-way")
            self.assertEqual(unpack_wire(c.receive())["id"], last)
            a.send(pack_wire(MESSAGE_REQUEST, 303))
            child = unpack_wire(b.receive())
            a.send(pack_wire(MESSAGE_RESPONSE, outer["id"], seq=outer["seq"], payload=b"outer"))
            self.sync_barrier(a)
            c.send(pack_wire(MESSAGE_REQUEST, 307))
            self.sync_barrier(c)
            self.assertEqual(trace, [(303, False), (b"outer", False), (307, False)])
            b.send(pack_wire(MESSAGE_REQUEST, 305))
            inner = unpack_wire(a.receive())
            a.send(pack_wire(MESSAGE_REQUEST, 309))
            a.send(pack_wire(MESSAGE_RESPONSE, inner["id"], payload=b"inner"))
            self.sync_barrier(a)
            b.send(pack_wire(MESSAGE_RESPONSE, child["id"], payload=b"child"))
            c.send(pack_wire(MESSAGE_RESPONSE, last, payload=b"fallback"))

        done = self.run_sync_exchange(respond, lambda: self.poll_until(lambda: len(self.replies) and len(trace) == 7))
        self.assertTrue(done)
        self.assertEqual(self.replies[0][1].payload, b"fallback")
        self.assertEqual(trace, [(303, False), (b"outer", False), (307, False), (305, False),
                                 (309, True), (b"inner", False), (b"child", False)])

    def test_parent_disconnect_sync_async_order(self):
        """A 断开时先解除等待，等当前同步链退栈并交付 A 的失败后再通知 onClose。"""
        for parent_sync in (False, True):
            for child_sync in (False, True):
                with self.subTest(parent_sync=parent_sync, child_sync=child_sync):
                    self._check_parent_disconnect(parent_sync, child_sync)

    def _check_parent_disconnect(self, parent_sync, child_sync):
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        closed = threading.Event()
        trace = []

        def on_close(client):
            if client == aid:
                trace.append("close A")
                closed.set()

        def call(client, sync):
            options = TaskOptions(client, 9650)

            def finish(_, reply):
                trace.append((client, reply and reply.payload))

            if sync:
                finish(client, self.host.task_sync(options))
            else:
                self.host.task_async(options, finish)

        def handle(client, env):
            if client == aid:
                call(bid, child_sync)
            else:
                trace.append(("B request", self.host.is_in_sync_wait()))
                self.host.reply(ReplyOptions(client, env.id, b"changed"))

        def respond():
            a.receive()
            a.send(pack_wire(MESSAGE_REQUEST, 401, ctrl=EnvelopeCtrl.EXPECT_REPLY))
            if parent_sync and not child_sync:
                self.assertTrue(unpack_wire(a.receive())["ctrl"] & EnvelopeCtrl.ERROR)
                a.close()
            child = unpack_wire(b.receive())
            if child_sync:
                self.assertTrue(self.host.close_client(aid))
                self.sync_barrier(b)
                self.assertFalse(closed.is_set())
            else:
                if not parent_sync:
                    a.close()
                self.assertTrue(closed.wait(2))
            b.send(pack_wire(MESSAGE_REQUEST, 403, ctrl=EnvelopeCtrl.EXPECT_REPLY))
            self.assertEqual(unpack_wire(b.receive())["payload"], b"changed")
            b.send(pack_wire(MESSAGE_RESPONSE, child["id"], payload=b"B"))

        def invoke():
            call(aid, parent_sync)
            return self.poll_until(lambda: len(trace) >= 4)

        self.on_task_hook = handle
        listener = self.host.on_close(on_close)
        self.assertTrue(self.run_sync_exchange(respond, invoke))
        self.host.off(listener)
        child = [("B request", child_sync), (bid, b"B")]
        parent = [(aid, None), "close A"]
        expected = child + parent if child_sync else parent + child
        self.assertEqual(trace, expected)
        self.assertEqual(self.closed.count(aid), 1)
        self.assertIsNotNone(self.close_snapshots[aid])
        self.assertIsNone(self.host.client_info(aid))
        self.assertFalse(self.host.is_in_sync_wait())

    def test_disconnect_concurrent_events_and_reentrant_send(self):
        """同一订阅的并发事件断连时按提交顺序失败，回调可以直接向另一连接发起任务。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        c, cid = self.connect_peer()
        a.send(pack_wire(MESSAGE_EVENT, 301, flag=9660, ctrl=EnvelopeCtrl.OPEN, seq=1))
        self.assertTrue(self.poll_until(lambda: self.host.event_count(9660) == 1))
        event = EventOptions(aid, 301)
        trace = []

        def record(_, reply):
            trace.append(reply and reply.payload)

        def outer(_, reply):
            trace.append(("A1", reply))
            self.host.task_async(TaskOptions(cid, 9663), record)

        def handle(client, env):
            if client == aid:
                self.host.task_async(TaskOptions(bid, 9661), record)
                self.host.task_async(TaskOptions(cid, 9662), record)
            elif client == bid:
                def inner(_, reply):
                    trace.append(("A3", reply))
                    self.host.reply_error(ReplyOptions(client, env.id, b"disconnected"))

                self.host.event_async(event, inner)

        self.on_task_hook = handle
        self.assertTrue(self.host.event_async(event, outer))
        self.assertTrue(self.host.event_async(event, lambda _, r: trace.append(("A2", r))))
        self.assertTrue(self.host.task_async(TaskOptions(cid, 9664), record))

        def respond():
            first = unpack_wire(a.receive())
            second = unpack_wire(a.receive())
            a.send(pack_wire(MESSAGE_REQUEST, 405))
            child = unpack_wire(b.receive())
            b.send(pack_wire(MESSAGE_REQUEST, 407, ctrl=EnvelopeCtrl.EXPECT_REPLY))
            nested = unpack_wire(a.receive())
            self.assertEqual([x["id"] for x in (first, second, nested)], [301] * 3)
            self.assertEqual(len({first["seq"], second["seq"], nested["seq"]}), 3)
            a.close()
            failure = unpack_wire(b.receive())
            self.assertEqual((failure["id"], failure["payload"]), (407, b"disconnected"))
            self.assertTrue(failure["ctrl"] & EnvelopeCtrl.ERROR)
            self.sync_barrier(b)
            self.assertEqual(trace, [("A1", None), ("A2", None), ("A3", None)])
            b.send(pack_wire(MESSAGE_RESPONSE, child["id"], payload=b"B"))
            self.sync_barrier(b)
            for flag, payload in ((9664, b"independent"), (9662, b"child"), (9663, b"follow-up")):
                request = unpack_wire(c.receive())
                self.assertEqual(request["flag"], flag)
                c.send(pack_wire(MESSAGE_RESPONSE, request["id"], payload=payload))

        self.assertTrue(self.run_sync_exchange(respond, lambda: self.poll_until(lambda: b"follow-up" in trace)))
        self.assertEqual(trace, [("A1", None), ("A2", None), ("A3", None), b"B", b"independent", b"child", b"follow-up"])
        self.assertEqual(self.closed, [aid])
        self.assertEqual([env.ctrl for _, env in self.events], [EnvelopeCtrl.OPEN, EnvelopeCtrl.END])
        self.assertEqual(self.replies, [])

    def test_disconnect_two_ancestors_with_early_stream_reply(self):
        """A → B → C 中，A 的提前回复尚未交付。A、B 断连后等 C 结束，逐层失败一次。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        c, cid = self.connect_peer()
        trace = []

        def record(client, reply):
            trace.append((client, reply and reply.payload))

        def handle(client, _):
            if client == aid:
                record(bid, self.host.task_sync(TaskOptions(bid, 9671)))
            else:
                record(cid, self.host.task_sync(TaskOptions(cid, 9672)))

        self.on_task_hook = handle
        stream_options = StreamOptions(aid, stream_type=StreamType.OPEN)

        def respond():
            stream = unpack_wire(a.receive())
            a.send(pack_wire(MESSAGE_REQUEST, 409))
            b.receive()
            b.send(pack_wire(MESSAGE_REQUEST, 411))
            child = unpack_wire(c.receive())
            a.send(pack_wire(MESSAGE_RESPONSE, stream["id"], seq=stream["seq"], payload=b"early"))
            self.sync_barrier(a)
            self.assertTrue(self.host.close_client(aid))
            self.assertTrue(self.host.close_client(bid))
            self.sync_barrier(c)
            self.assertEqual(self.closed, [])
            self.assertEqual(trace, [])
            c.send(pack_wire(MESSAGE_RESPONSE, child["id"], payload=b"C"))

        record(aid, self.run_sync_exchange(respond, lambda: self.host.stream_sync(stream_options)))
        self.assertEqual(trace, [(cid, b"C"), (bid, None), (aid, None)])
        self.assertEqual(self.closed, [])
        self.assertTrue(self.poll_until(lambda: len(self.closed) == 2))
        self.assertCountEqual(self.closed, [aid, bid])

    def test_async_cancel_disconnect_and_late_reply(self):
        """取消已发送的任务，丢弃迟到回复，断开 A 只清理 A 自身的异步请求。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        results = []
        first = self.host.task_async(TaskOptions(aid, 9700))
        self.assertEqual(unpack_wire(a.receive())["id"], first)
        cancelled = self.host.task_async(TaskOptions(bid, 9701), lambda _, r: results.append(("cancel", r)))
        self.assertTrue(self.host.cancel(CancelOptions(bid, cancelled)))
        self.assertEqual(results, [("cancel", None)])
        self.assertEqual(unpack_wire(b.receive())["id"], cancelled)
        cancel = unpack_wire(b.receive())
        self.assertEqual((cancel["type"], cancel["id"]), (MESSAGE_CANCEL, cancelled))
        b.send(pack_wire(MESSAGE_RESPONSE, cancelled, payload=b"late"))
        self.assertTrue(self.host.task_async(TaskOptions(aid, 9702), lambda _, r: results.append(("close", r))))
        last = self.host.task_async(TaskOptions(bid, 9703), lambda _, r: results.append(("ok", r.payload)))
        a.close()
        self.assertTrue(self.poll_until(lambda: aid in self.closed))
        self.assertEqual(unpack_wire(b.receive())["id"], last)
        b.send(pack_wire(MESSAGE_RESPONSE, last, payload=b"alive"))
        self.assertTrue(self.poll_until(lambda: len(results) == 3))
        self.assertEqual(results, [("cancel", None), ("close", None), ("ok", b"alive")])
        self.assertEqual(self.replies, [])

    def test_stream_and_event_sequential_seq_and_disconnect_cleanup(self):
        """验证出站流与事件订阅统一分配递增偶数 seq、重复订阅更新及断连清理。"""
        peer, client_id = self.connect_peer()

        stream_id = self.host.stream(
            StreamOptions(client_id=client_id, flag=500, payload=b"s-open", stream_type=StreamType.OPEN)
        )
        self.assertTrue(stream_id > 0 and stream_id % 2 == 0)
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
        self.assertEqual([f1["ctrl"], f2["ctrl"], f3["ctrl"]], [int(EnvelopeCtrl.OPEN), 0, int(EnvelopeCtrl.END)])

        peer.send(pack_wire(MESSAGE_EVENT, 901, flag=333, payload=b"initial-filter", ctrl=int(EnvelopeCtrl.OPEN), seq=1))
        self.assertTrue(self.poll_until(lambda: self.host.event_count(333) == 1))
        peer.send(pack_wire(MESSAGE_EVENT, 901, flag=333, payload=b"updated-filter", ctrl=int(EnvelopeCtrl.OPEN), seq=2))
        self.assertTrue(self.poll_until(lambda: len(self.events) == 2))
        self.assertEqual(self.host.event_count(333), 1)
        items = self.host.event_envelopes(333)
        self.assertEqual(len(items), 1)
        self.assertEqual(items[0].client_id, client_id)
        self.assertEqual(items[0].id, 901)
        self.assertEqual(items[0].flag, 333)
        self.assertEqual(items[0].payload, b"updated-filter")
        peer.send(pack_wire(MESSAGE_EVENT, 901, flag=333, ctrl=EnvelopeCtrl.OPEN, seq=3))
        self.assertTrue(self.poll_until(lambda: len(self.events) == 3))
        self.assertEqual([item.payload for item in self.host.event_envelopes(333)], [b""])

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

    def test_peer_cancels_sync_parent_during_sync_child(self):
        """对端取消同步父调用，B 仍能反向调用。退栈前后的迟到回复都不进入 onReply。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        trace = []
        done = threading.Event()

        def handle(client, env):
            if client == aid:
                trace.append(self.host.task_sync(TaskOptions(bid, 6111)).payload)
            else:
                trace.append(("B request", self.host.is_in_sync_wait()))
                self.host.reply(ReplyOptions(client, env.id, b"ok"))

        self.on_task_hook = handle

        def respond():
            outer = unpack_wire(a.receive())
            a.send(pack_wire(MESSAGE_REQUEST, 101))
            child = unpack_wire(b.receive())
            for _ in range(2):
                a.send(pack_wire(MESSAGE_CANCEL, outer["id"]))
                self.sync_barrier(a)
            a.send(pack_wire(MESSAGE_RESPONSE, outer["id"], payload=b"late"))
            self.sync_barrier(a)
            b.send(pack_wire(MESSAGE_REQUEST, 103, ctrl=EnvelopeCtrl.EXPECT_REPLY))
            self.assertEqual(unpack_wire(b.receive())["payload"], b"ok")
            b.send(pack_wire(MESSAGE_RESPONSE, child["id"], payload=b"B"))
            self.sync_barrier(b)
            a.send(pack_wire(MESSAGE_RESPONSE, outer["id"], payload=b"late-again"))
            self.sync_barrier(a)
            done.set()

        def invoke():
            trace.append(("A", self.host.task_sync(TaskOptions(aid, 6110))))
            return self.poll_until(done.is_set)

        self.assertTrue(self.run_sync_exchange(respond, invoke))
        self.assertEqual(trace, [("B request", True), b"B", ("A", None)])
        self.assertEqual(self.cancels, [])
        self.assertEqual(self.replies, [])

    def test_host_cancels_early_sync_reply_with_async_pending(self):
        """取消同步 A 已暂存的提前回复，等待同步 B 退出即可，异步 C 继续独立等待。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        c, cid = self.connect_peer()
        trace = []
        parent = None

        def handle(client, env):
            if client == aid:
                self.host.task_async(TaskOptions(cid, 6122), lambda _, r: trace.append(r.payload))
                trace.append(self.host.task_sync(TaskOptions(bid, 6121)).payload)
            else:
                trace.append(self.host.cancel(CancelOptions(aid, parent)))
                self.host.reply(ReplyOptions(client, env.id, b"ok"))

        self.on_task_hook = handle

        def respond():
            nonlocal parent
            parent = unpack_wire(a.receive())["id"]
            a.send(pack_wire(MESSAGE_REQUEST, 105))
            child = unpack_wire(b.receive())
            a.send(pack_wire(MESSAGE_RESPONSE, parent, payload=b"early"))
            self.sync_barrier(a)
            b.send(pack_wire(MESSAGE_REQUEST, 107, ctrl=EnvelopeCtrl.EXPECT_REPLY))
            cancel = unpack_wire(a.receive())
            self.assertEqual((cancel["type"], cancel["id"]), (MESSAGE_CANCEL, parent))
            self.assertEqual(unpack_wire(b.receive())["payload"], b"ok")
            self.assertEqual(trace, [True])
            b.send(pack_wire(MESSAGE_RESPONSE, child["id"], payload=b"B"))

        result = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(aid, 6120)))
        self.assertIsNone(result)
        self.assertEqual(trace, [True, b"B"])
        self.host.poll()
        req = unpack_wire(c.receive())
        c.send(pack_wire(MESSAGE_RESPONSE, req["id"], payload=b"C"))
        self.assertTrue(self.poll_until(lambda: trace == [True, b"B", b"C"]))
        self.assertEqual(self.replies, [])

    def test_cancel_whole_stream_across_reentrant_frames(self):
        """整流取消一次结算全部在途异步帧，其他连接继续等待其独立回复。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        trace = []
        self.assertTrue(self.host.stream_async(StreamOptions(aid, stream_type=StreamType.OPEN),
                                               lambda _, r: trace.append(("A1", r))))
        outer = unpack_wire(a.receive())
        frame = StreamOptions(aid, task_id=outer["id"])
        self.assertTrue(self.host.stream_async(frame, lambda _, r: trace.append(("frame", r))))

        middle = unpack_wire(a.receive())

        def handle(client, env):
            if client == aid:
                self.host.task_async(TaskOptions(bid, 6125), lambda _, r: trace.append(r.payload))
            else:
                def inner(_, reply):
                    trace.append(("A2", reply))
                    self.host.reply_error(ReplyOptions(client, env.id, b"cancelled"))

                self.host.stream_async(frame, inner)

        self.on_task_hook = handle

        def respond():
            a.send(pack_wire(MESSAGE_REQUEST, 109))
            child = unpack_wire(b.receive())
            b.send(pack_wire(MESSAGE_REQUEST, 111, ctrl=EnvelopeCtrl.EXPECT_REPLY))
            nested = unpack_wire(a.receive())
            self.assertEqual(nested["id"], outer["id"])
            self.assertNotEqual(nested["seq"], outer["seq"])
            a.send(pack_wire(MESSAGE_CANCEL, outer["id"], seq=0))
            self.assertEqual(unpack_wire(b.receive())["payload"], b"cancelled")
            self.assertEqual(trace, [("A1", None), ("frame", None), ("A2", None)])
            a.send(pack_wire(MESSAGE_RESPONSE, middle["id"], seq=middle["seq"]))
            a.send(pack_wire(MESSAGE_RESPONSE, nested["id"], seq=nested["seq"]))
            self.sync_barrier(a)
            b.send(pack_wire(MESSAGE_RESPONSE, child["id"], payload=b"B"))

        self.assertTrue(self.run_sync_exchange(respond, lambda: self.poll_until(lambda: len(trace) == 4)))
        self.assertEqual(trace, [("A1", None), ("frame", None), ("A2", None), b"B"])
        self.assertEqual((self.cancels, self.replies), ([], []))

    def test_cancel_stream_with_sync_and_async_frames(self):
        """取消同一条流时立即撤销等待资格，异步帧回调等嵌套调用退出。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        trace = []

        def handle(_, env):
            trace.append(self.host.task_sync(TaskOptions(bid, 6126)).payload)

        self.on_task_hook = handle
        self.assertTrue(self.host.stream_async(StreamOptions(aid, stream_type=StreamType.OPEN),
                                               lambda _, r: trace.append(("async", r))))
        opening = unpack_wire(a.receive())
        stream_id = opening["id"]

        def respond():
            frame = unpack_wire(a.receive())
            self.assertEqual(frame["id"], stream_id)
            self.assertNotEqual(frame["seq"], opening["seq"])
            a.send(pack_wire(MESSAGE_REQUEST, 113))
            inner = unpack_wire(b.receive())
            a.send(pack_wire(MESSAGE_CANCEL, stream_id))
            for seq in (opening["seq"], frame["seq"]):
                a.send(pack_wire(MESSAGE_RESPONSE, stream_id, seq=seq, payload=b"late"))
            self.sync_barrier(a)
            self.assertEqual(trace, [])
            b.send(pack_wire(MESSAGE_RESPONSE, inner["id"], payload=b"B"))

        options = StreamOptions(aid, task_id=stream_id)
        result = self.run_sync_exchange(respond, lambda: self.host.stream_sync(options))
        self.assertIsNone(result)
        self.assertEqual(trace, [b"B"])
        self.assertTrue(self.poll_until(lambda: len(trace) == 2))
        self.assertEqual(trace, [b"B", ("async", None)])
        self.assertEqual((self.cancels, self.replies), ([], []))

    def test_async_frames_complete_by_seq_during_sync(self):
        """逆序回复在同步等待中逐帧匹配，专属回调和 onReply 退出后按接收顺序各执行一次。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        stream_id = self.host.stream(StreamOptions(bid, stream_type=StreamType.OPEN))
        self.assertEqual(unpack_wire(b.receive())["id"], stream_id)
        trace = []

        def record(index, reply):
            trace.append((index, reply.seq, reply.payload, self.host.is_in_sync_wait()))

        self.host.on_reply(lambda _, r: record(None, r))
        frames = []
        for i in range(16):
            callback = (lambda _, r, index=i: record(index, r)) if i % 2 else None
            self.assertTrue(self.host.stream_async(StreamOptions(bid, task_id=stream_id, payload=bytes([i])), callback))
            frames.append(unpack_wire(b.receive()))
        self.assertEqual([f["payload"][0] for f in frames], list(range(16)))
        self.assertFalse(self.host.cancel(CancelOptions(0, stream_id)))

        def respond():
            outer = unpack_wire(a.receive())
            for frame in reversed(frames):
                data = pack_wire(MESSAGE_RESPONSE, stream_id, seq=frame["seq"], payload=frame["payload"])
                b.send(data)
                b.send(data)
            self.sync_barrier(b)
            a.send(pack_wire(MESSAGE_RESPONSE, outer["id"]))

        result = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(aid, 6127)))
        self.assertIsNotNone(result)
        self.assertEqual(trace, [])
        self.assertTrue(self.poll_until(lambda: len(trace) == 16))
        self.assertEqual(trace, [(i if i % 2 else None, frames[i]["seq"], bytes([i]), False)
                                 for i in reversed(range(16))])
        self.assertEqual(len(self.replies), 8)

    def test_cancel_queued_task_and_flush_only_dependent_stream(self):
        """反调中取消未发送任务。同流同步步进仅带出依赖的 OPEN，独立任务留给主循环。"""
        peer, client = self.connect_peer()
        trace = []

        def record(_, reply):
            trace.append((reply and reply.payload, self.host.is_in_sync_wait()))

        def handle(cid, env):
            cancelled = self.host.task_async(TaskOptions(cid, 6134), record)
            self.host.cancel(CancelOptions(cid, cancelled))
            self.host.task_async(TaskOptions(cid, 6135, b"later"), record)
            self.host.stream_async(StreamOptions(cid, 200, payload=b"open", stream_type=StreamType.OPEN), record)
            step = self.host.stream_sync(StreamOptions(cid, 200, payload=b"step"))
            self.host.reply(ReplyOptions(cid, env.id, step.payload))

        self.on_task_hook = handle

        def respond():
            outer = unpack_wire(peer.receive())
            peer.send(pack_wire(MESSAGE_REQUEST, 117, ctrl=EnvelopeCtrl.EXPECT_REPLY))
            self.assertEqual(unpack_wire(peer.receive())["type"], MESSAGE_CANCEL)
            opening, step = (unpack_wire(peer.receive()) for _ in range(2))
            self.assertEqual([opening["payload"], step["payload"]], [b"open", b"step"])
            for frame in (opening, step):
                peer.send(pack_wire(MESSAGE_RESPONSE, 200, seq=frame["seq"], payload=frame["payload"]))
            self.assertEqual(unpack_wire(peer.receive())["payload"], b"step")
            peer.send(pack_wire(MESSAGE_RESPONSE, outer["id"], payload=b"done"))

        result = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(client, 6133)))
        self.assertEqual(result.payload, b"done")
        self.assertEqual(trace, [])
        self.host.poll()
        self.assertEqual(trace, [(None, False), (b"open", False)])
        later = unpack_wire(peer.receive())
        self.assertEqual((later["flag"], later["payload"]), (6135, b"later"))
        peer.send(pack_wire(MESSAGE_RESPONSE, later["id"], payload=b"ok"))
        self.assertTrue(self.poll_until(lambda: len(trace) == 3))
        self.assertEqual(trace[-1], (b"ok", False))

    def test_on_reply_requires_live_call(self):
        """迟到、重复、错连接、错序号和无匹配任务的回复均丢弃，合法无专属回调的回复仍交给 onReply。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        first = self.host.task_async(TaskOptions(aid, 6130))
        self.assertEqual(unpack_wire(a.receive())["id"], first)
        self.assertTrue(self.host.cancel(CancelOptions(aid, first)))
        self.assertEqual(unpack_wire(a.receive())["type"], MESSAGE_CANCEL)
        done = threading.Event()

        def respond():
            a.send(pack_wire(MESSAGE_RESPONSE, first, payload=b"late"))
            self.sync_barrier(a)
            done.set()

        self.assertTrue(self.run_sync_exchange(respond, lambda: self.poll_until(done.is_set)))
        current = self.host.task_async(TaskOptions(aid, 6131))
        concurrent = self.host.task_async(TaskOptions(bid, 6132))
        done.clear()

        def exchange():
            self.assertEqual(unpack_wire(a.receive())["id"], current)
            self.assertEqual(unpack_wire(b.receive())["id"], concurrent)
            b.send(pack_wire(MESSAGE_RESPONSE, current, payload=b"wrong-client"))
            b.send(pack_wire(MESSAGE_RESPONSE, concurrent + 2, payload=b"unknown"))
            self.sync_barrier(b)
            a.send(pack_wire(MESSAGE_RESPONSE, current, seq=2, payload=b"wrong-seq"))
            a.send(pack_wire(MESSAGE_RESPONSE, first, payload=b"late-again"))
            a.send(pack_wire(MESSAGE_RESPONSE, current, payload=b"valid"))
            self.sync_barrier(a)
            b.send(pack_wire(MESSAGE_RESPONSE, concurrent, ctrl=EnvelopeCtrl.ERROR, payload=b"error"))
            b.send(pack_wire(MESSAGE_RESPONSE, concurrent, payload=b"duplicate"))
            self.sync_barrier(b)
            done.set()

        self.assertTrue(self.run_sync_exchange(exchange, lambda: self.poll_until(done.is_set)))
        self.assertEqual([(client, e.id, e.payload) for client, e in self.replies],
                         [(aid, current, b"valid"), (bid, concurrent, b"error")])

    def test_cancel_outbound_and_inbound(self):
        """验证主动取消挂起的异步任务以及接收客户端发来的取消帧。"""
        peer, client_id = self.connect_peer()
        outcomes = []
        self.assertTrue(
            self.host.task_async(
                TaskOptions(client_id=client_id, flag=6100, payload=b"work"),
                callback=lambda cid, rep: outcomes.append((cid, rep)),
            ) > 0
        )
        sent = unpack_wire(peer.receive())
        self.assertTrue(self.host.cancel(CancelOptions(client_id=client_id, task_id=sent["id"], payload=b"abort")))
        cancel_wire = unpack_wire(peer.receive())
        self.assertEqual((cancel_wire["type"], cancel_wire["id"], cancel_wire["payload"]), (MESSAGE_CANCEL, sent["id"], b"abort"))
        self.assertEqual(outcomes, [(client_id, None)])

        # 验证 task_async 返回偶数 task_id 以及 cancel(seq=...) 精确取消单帧
        stream_outcomes = []
        async_tid = self.host.task_async(
            TaskOptions(client_id=client_id, flag=6101, payload=b"tid-check"),
            callback=lambda cid, rep: outcomes.append(("tid", cid, rep)),
        )
        self.assertGreater(async_tid, 0)
        self.assertEqual(async_tid % 2, 0)
        sent2 = unpack_wire(peer.receive())
        self.assertEqual(sent2["id"], async_tid)
        self.assertTrue(self.host.cancel(CancelOptions(client_id=client_id, task_id=async_tid)))
        cancel_wire2 = unpack_wire(peer.receive())
        self.assertEqual(cancel_wire2["id"], async_tid)

        self.assertTrue(self.host.stream_async(StreamOptions(client_id=client_id, task_id=0, flag=6200, stream_type=StreamType.OPEN), callback=lambda cid, rep: stream_outcomes.append(("f1", cid, rep))))
        f1 = unpack_wire(peer.receive())
        self.assertTrue(self.host.stream_async(StreamOptions(client_id=client_id, task_id=f1["id"], flag=6200, stream_type=StreamType.FRAME), callback=lambda cid, rep: stream_outcomes.append(("f2", cid, rep))))
        f2 = unpack_wire(peer.receive())
        self.assertTrue(self.host.cancel(CancelOptions(client_id=client_id, task_id=f1["id"], seq=f1["seq"])))
        cancel_f1 = unpack_wire(peer.receive())
        self.assertEqual((cancel_f1["type"], cancel_f1["id"], cancel_f1["seq"]), (MESSAGE_CANCEL, f1["id"], f1["seq"]))
        self.assertEqual(stream_outcomes, [("f1", client_id, None)])
        self.assertEqual(f2["id"], f1["id"])
        self.assertGreater(f2["seq"], f1["seq"])
        peer.send(pack_wire(MESSAGE_RESPONSE, f2["id"], seq=f2["seq"], payload=b"f2-ok"))
        self.assertTrue(self.poll_until(lambda: len(stream_outcomes) == 2))
        self.assertEqual(stream_outcomes[1][0], "f2")
        self.assertEqual(stream_outcomes[1][2].payload, b"f2-ok")

        peer.send(pack_wire(MESSAGE_CANCEL, 777, payload=b"peer-cancel"))
        self.assertTrue(self.poll_until(lambda: len(self.cancels) == 1))
        self.assertEqual(self.cancels[0][1].id, 777)
        self.assertEqual(self.cancels[0][1].payload, b"peer-cancel")

    def test_reply_dedup_close_client_and_max_frame_rejection(self):
        """验证单次回复防重、主动 close_client 隔离与超 64 MiB 单帧发送前置拒绝。"""
        peer_a, cid_a = self.connect_peer()
        peer_b, cid_b = self.connect_peer()
        self.assertNotEqual(cid_a, cid_b)

        dedup_results = []

        def double_reply_hook(cid, env):
            if env.flag == 7100:
                r1 = self.host.reply(ReplyOptions(cid, env.id, payload=b"first", seq=env.seq))
                r2 = self.host.reply(ReplyOptions(cid, env.id, payload=b"second", seq=env.seq))
                r3 = self.host.reply_error(ReplyOptions(cid, env.id, payload=b"err", seq=env.seq))
                dedup_results.extend([r1, r2, r3])

        self.on_task_hook = double_reply_hook
        peer_a.send(pack_wire(MESSAGE_REQUEST, 91, ctrl=int(EnvelopeCtrl.EXPECT_REPLY), flag=7100, payload=b"x"))
        self.assertTrue(self.poll_until(lambda: len(dedup_results) == 3))
        self.assertEqual(dedup_results, [True, False, False])
        first_wire = unpack_wire(peer_a.receive())
        self.assertEqual(first_wire["payload"], b"first")

        # 超 64 MiB 单帧在发送端被前置拒绝，且不影响存活连接
        oversized = bytes(64 * 1024 * 1024 - 47)
        self.assertEqual(self.host.task(TaskOptions(client_id=cid_a, flag=7101, payload=oversized)), 0)

        # 主动断开 peer_a，挂起异步请求结算为 None，peer_b 仍可正常通信
        pending_a = queue.Queue()
        self.assertGreater(
            self.host.task_async(
                TaskOptions(client_id=cid_a, flag=7102, payload=b"wait"),
                callback=lambda cid, rep: pending_a.put((cid, rep)),
            ),
            0,
        )
        _ = unpack_wire(peer_a.receive())
        self.assertTrue(self.host.close_client(cid_a))
        self.assertFalse(self.host.close_client(cid_a))
        self.assertTrue(self.poll_until(lambda: cid_a in self.closed))
        self.assertEqual(pending_a.get(timeout=2), (cid_a, None))

        # peer_b 依然存活且可正常往返
        self.assertGreater(self.host.task(TaskOptions(client_id=cid_b, flag=7103, payload=b"alive")), 0)
        b_wire = unpack_wire(peer_b.receive())
        self.assertEqual((b_wire["flag"], b_wire["payload"]), (7103, b"alive"))

    def test_registered_ports_do_not_consume_listen_attempts(self):
        """仅持有注册锁，保留 TCP 端口空闲，验证启动时确实跳过了所有在线记录。"""
        self.host.destroy()
        directory = Path(_TEST_RUNTIME_DIR) / "hosts"
        pid = os.getpid()
        for port in range(HOST_PORT_START, HOST_PORT_START + MAX_LISTEN_ATTEMPTS):
            record = directory / f"{pid}-{port}.json"
            stream = record.open("w+b", buffering=0)
            self.addCleanup(record.unlink, missing_ok=True)
            self.addCleanup(stream.close)
            stream.write(json.dumps({"hostPort": port, "processId": pid}).encode())
            if os.name == "nt":
                import msvcrt
                stream.seek(0x7FFFFFF0)  # kWinLivenessLockOffset
                msvcrt.locking(stream.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(stream, fcntl.LOCK_EX | fcntl.LOCK_NB)

        self.assertTrue(self.host.init_external(InitOptions(host_type="next-host"), on_wakeup=lambda: None))
        self.assertGreaterEqual(self.host.host_info().host_port, HOST_PORT_START + MAX_LISTEN_ATTEMPTS)
        self.assertEqual(len(self.host.list_hosts()), MAX_LISTEN_ATTEMPTS + 1)

    def test_all_ports_occupied_fails_init_and_allows_retry(self):
        """连续 30 个未注册端口均被占用时启动失败，释放一个端口后可以重试。"""
        self.host.destroy()
        blockers = []
        try:
            for p in range(HOST_PORT_START, HOST_PORT_START + MAX_LISTEN_ATTEMPTS):
                sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                try:
                    # 与宿主 POSIX 监听选项一致，避免将 TIME_WAIT 的可复用端口误判为已占用。
                    if os.name == "posix":
                        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                    sock.bind(("127.0.0.1", p))
                    sock.listen(1)
                    blockers.append(sock)
                except OSError:
                    # 已被外部进程占用，同样达到占满目标
                    sock.close()
            self.assertFalse(self.host.init_external(InitOptions(host_type="blocked-host"), on_wakeup=lambda: None))
            self.assertIsNone(self.host.host_info())

            # 释放一个我们绑定的端口，重试应立即成功
            freed = blockers.pop()
            freed_port = freed.getsockname()[1]
            freed.close()
            self.assertTrue(self.host.init_external(InitOptions(host_type="retried-host"), on_wakeup=lambda: None))
            info = self.host.host_info()
            self.assertIsNotNone(info)
            self.assertEqual(info.host_port, freed_port)
        finally:
            for sock in blockers:
                sock.close()

    def test_foreign_thread_rejected_before_id_allocation(self):
        """业务调用在进入调度器前拒绝错误线程，不消耗任务 ID 和流序号。"""
        peer, client = self.connect_peer()
        first = self.host.task(TaskOptions(client, 7200))
        self.assertEqual(unpack_wire(peer.receive())["id"], first)
        results = []

        def run():
            results.extend([
                self.host.task(TaskOptions(client, 7201)),
                self.host.task_async(TaskOptions(client, 7202)),
                self.host.stream(StreamOptions(client, stream_type=StreamType.OPEN)),
                self.host.client_info(client),
                self.host.list_clients(),
                self.host.off(self.listener_id),
            ])

        worker = threading.Thread(target=run)
        worker.start()
        worker.join(3)
        self.assertFalse(worker.is_alive())
        self.assertEqual(results, [0, 0, 0, None, [], False])
        self.assertEqual(self.host.task(TaskOptions(client, 7203)), first + 2)
        self.assertEqual(unpack_wire(peer.receive())["flag"], 7203)
        self.assertEqual(self.host.client_info(client).client_id, client)

    def test_listener_snapshot_during_nested_sync(self):
        """外层移除的监听器仍完成本轮，嵌套派发使用新快照，最后一份快照退出后释放。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        trace = []
        old = RuntimeCallbacks(on_task=lambda _, env: trace.append(("old", env.id)))
        old_ref = weakref.ref(old)
        old_id = self.host.on(old)
        del old

        def handle(_, env):
            if env.id != 121:
                return
            trace.append(("off", self.host.off(old_id)))
            new_id = self.host.on_task(lambda _, e: trace.append(("new", e.id)))
            trace.append(("nested", self.host.task_sync(TaskOptions(bid, 7205)).payload))
            self.host.off(new_id)

        def respond():
            outer = unpack_wire(a.receive())
            a.send(pack_wire(MESSAGE_REQUEST, 121))
            inner = unpack_wire(b.receive())
            b.send(pack_wire(MESSAGE_REQUEST, 123))
            b.send(pack_wire(MESSAGE_RESPONSE, inner["id"], payload=b"B"))
            a.send(pack_wire(MESSAGE_RESPONSE, outer["id"], payload=b"A"))

        self.on_task_hook = handle
        reply = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(aid, 7204)))
        self.assertEqual(reply.payload, b"A")
        self.assertEqual(trace, [("off", True), ("new", 123), ("nested", b"B"), ("old", 121)])
        self.assertIsNone(old_ref())

    def test_closing_client_cannot_send_during_callbacks(self):
        """断开时异步失败和 onClose 都能查询身份，发送已关闭，另一连接仍正常通信。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        info = self.host.client_info(aid)
        trace = []

        def record(client, stage):
            trace.append((stage, self.host.client_info(client), self.host.task(TaskOptions(client, 7206))))
            self.host.task(TaskOptions(bid, 7207, stage))

        self.host.on_close(lambda client: record(client, b"close") if client == aid else None)
        self.assertTrue(self.host.task_async(TaskOptions(aid, 7208), lambda client, _: record(client, b"cancel")))
        self.assertEqual(unpack_wire(a.receive())["version"], info.envelope_proto_version)
        a.close()
        self.assertTrue(self.poll_until(lambda: len(trace) == 2))
        self.assertEqual(trace, [(b"cancel", info, 0), (b"close", info, 0)])
        self.assertIsNone(self.host.client_info(aid))
        self.assertEqual([unpack_wire(b.receive())["payload"] for _ in range(2)], [b"cancel", b"close"])

    def test_client_metadata_layout(self):
        """空元数据夹在两条不同长度的记录之间，列表与单条查询应完全一致。"""
        expected = {}
        for data in (b"abc", b"", bytes(range(256)) * 1024):
            hello = {"protocol": "rapidlink", "version": 1}
            if data:
                hello.update(metadata=base64.b64encode(data).decode("ascii"), metadataEncoding="base64")
            _, cid = self.connect_peer(init_payload=json.dumps(hello).encode("utf-8"))
            expected[cid] = data

        clients = self.host.list_clients()
        self.assertEqual(len(clients), len(expected))
        self.assertEqual({info.client_id: info.metadata for info in clients}, expected)
        for info in clients:
            self.assertEqual(info, self.host.client_info(info.client_id))

    def test_client_identity_and_error_auto_reply(self):
        """验证客户端握手身份快照（含 on_close 内可读）、list_clients 与 Python on_task 抛错自动回 ERROR。"""
        raw_meta = b"\x00\xab\xcd\xffpy-client"
        init_payload = json.dumps(
            {
                "protocol": "rapidlink",
                "version": 1,
                "processId": 42424,
                "metadata": base64.b64encode(raw_meta).decode("ascii"),
                "metadataEncoding": "base64",
            },
            separators=(",", ":"),
        ).encode("utf-8")
        peer, client_id = self.connect_peer(init_payload=init_payload)

        info = self.host.client_info(client_id)
        self.assertIsNotNone(info)
        self.assertEqual(info.client_id, client_id)
        self.assertEqual(info.process_id, 42424)
        self.assertEqual(info.metadata, raw_meta)
        listed = self.host.list_clients()
        self.assertEqual(len(listed), 1)
        self.assertEqual(listed[0], info)

        # 触发 on_task 抛异常，验证自动返回 RESPONSE | ERROR
        def boom(_cid, env):
            if env.flag == 7001:
                raise RuntimeError("py boom")

        self.on_task_hook = boom
        peer.send(pack_wire(MESSAGE_REQUEST, 55, ctrl=int(EnvelopeCtrl.EXPECT_REPLY), flag=7001, payload=b"x"))
        self.assertTrue(self.poll_until(lambda: any(e.flag == 7001 for _, e in self.tasks)))
        reply = unpack_wire(peer.receive())
        self.assertEqual(reply["type"], MESSAGE_RESPONSE)
        self.assertEqual(reply["id"], 55)
        self.assertTrue((reply["ctrl"] & int(EnvelopeCtrl.ERROR)) != 0)
        self.assertIn(b"py boom", reply["payload"])

        # 关闭连接：on_close 回调内仍能查到身份，但 list_clients 已移除，返回后 client_info 为 None
        peer.close()
        self.assertTrue(self.poll_until(lambda: client_id in self.closed))
        closed_snap = self.close_snapshots.get(client_id)
        self.assertIsNotNone(closed_snap)
        self.assertEqual(closed_snap, info)
        self.assertEqual(self.clients_during_close.get(client_id), [])
        self.assertIsNone(self.host.client_info(client_id))

    def test_reply_then_exception_and_deferred_reply(self):
        """同步回复后抛异常不能再回 ERROR，下一条请求仍可在回调退出后独立回复。"""
        peer, client = self.connect_peer()
        results = []

        def handle(cid, env):
            if env.id == 101:
                results.append(self.host.reply(ReplyOptions(cid, env.id, b"first")))
                raise RuntimeError("after reply")

        self.on_task_hook = handle
        for task in (101, 103):
            peer.send(pack_wire(MESSAGE_REQUEST, task, ctrl=EnvelopeCtrl.EXPECT_REPLY))
        self.assertTrue(self.poll_until(lambda: len(self.tasks) == 2))
        self.assertEqual(results, [True])
        self.assertFalse(self.host.reply_error(ReplyOptions(client, 101)))
        self.assertTrue(self.host.reply(ReplyOptions(client, 103, b"later")))
        frames = [unpack_wire(peer.receive()) for _ in range(2)]
        self.assertEqual([(f["id"], f["payload"]) for f in frames], [(101, b"first"), (103, b"later")])

    def test_destroy_during_accept_and_restart(self):
        """TCP 刚连入就销毁，覆盖监听线程重挂 async_accept 与主线程退出交错的时机。"""
        for _ in range(20):
            port = self.host.host_info().host_port
            with socket.create_connection(("127.0.0.1", port), timeout=2):
                self.host.destroy()
            self.assertIsNone(self.host.host_info())
            self.assertTrue(self.host.init_external(
                InitOptions(host_type=self.host_name), on_wakeup=self.wake_event.set))
        status, _, _ = local_http_request(self.host.host_info().host_port, "GET", "/.rapidlink/v1/info")
        self.assertEqual(status, 200)

    def test_destroy_with_concurrent_calls(self):
        """销毁时所有在途异步调用按原提交顺序各失败一次，未提交成功的调用不回调。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        trace = []

        def submit(client, flag):
            return self.host.task_async(TaskOptions(client, flag), lambda _, r: trace.append((flag, r)))

        def handle(client, env):
            if client == aid:
                submit(bid, 7103)
                submit(bid, 7104)
            else:
                self.host.destroy()

        self.on_task_hook = handle
        self.assertFalse(submit(999999, 7100))
        self.assertTrue(submit(aid, 7101))
        self.assertTrue(submit(bid, 7102))
        self.assertEqual(unpack_wire(a.receive())["flag"], 7101)
        a.send(pack_wire(MESSAGE_REQUEST, 101))
        self.assertTrue(self.poll_until(lambda: len(self.tasks) == 1))
        self.assertEqual([unpack_wire(b.receive())["flag"] for _ in range(3)], [7102, 7103, 7104])
        b.send(pack_wire(MESSAGE_REQUEST, 103))
        self.assertTrue(self.poll_until(lambda: len(self.tasks) == 2))
        self.assertEqual(trace, [(flag, None) for flag in range(7101, 7105)])

    def test_destroy_from_async_reply_after_nested_sync(self):
        """嵌套调用退出后，延期回调可销毁宿主。其余等待各失败一次。"""
        a, aid = self.connect_peer()
        b, bid = self.connect_peer()
        trace = []

        def destroy(_, reply):
            trace.append(reply.payload)
            self.host.destroy()

        def handle(_, env):
            trace.append(("inner", self.host.task_sync(TaskOptions(bid, 7112)).payload))

        self.on_task_hook = handle
        first = self.host.task_async(TaskOptions(aid, 7110), destroy)
        self.assertTrue(self.host.task_async(TaskOptions(bid, 7111), lambda _, r: trace.append(("pending", r))))

        def respond():
            self.assertEqual(unpack_wire(a.receive())["id"], first)
            outer = unpack_wire(a.receive())
            self.assertEqual(outer["flag"], 7113)
            a.send(pack_wire(MESSAGE_REQUEST, 115))
            self.assertEqual(unpack_wire(b.receive())["flag"], 7111)
            inner = unpack_wire(b.receive())
            self.assertEqual(inner["flag"], 7112)
            a.send(pack_wire(MESSAGE_RESPONSE, first, payload=b"destroy"))
            self.sync_barrier(a)
            self.assertEqual(trace, [])
            b.send(pack_wire(MESSAGE_RESPONSE, inner["id"], payload=b"B"))
            a.send(pack_wire(MESSAGE_RESPONSE, outer["id"], payload=b"A"))

        result = self.run_sync_exchange(respond, lambda: self.host.task_sync(TaskOptions(aid, 7113)))
        self.assertEqual(result.payload, b"A")
        self.assertEqual(trace, [("inner", b"B")])
        self.host.poll()
        self.assertEqual(trace, [("inner", b"B"), b"destroy", ("pending", None)])
        self.assertIsNone(self.host.host_info())

    def test_reject_unload_in_callback_and_on_foreign_thread(self):
        peer, _ = self.connect_peer()
        rejected = []

        def attempt_close(*args):
            try:
                self.host.close()
            except RuntimeSdkError:
                rejected.append(threading.get_ident())

        worker = threading.Thread(target=attempt_close)
        worker.start()
        worker.join()
        self.assertEqual(rejected, [worker.ident])
        self.on_task_hook = attempt_close
        peer.send(pack_wire(MESSAGE_REQUEST, 58, flag=7003))
        self.assertTrue(self.poll_until(lambda: len(rejected) == 2))
        self.assertEqual(rejected[-1], threading.get_ident())
        self.assertIsNotNone(self.host.host_info())

    def test_deferred_destroy_inside_callback(self):
        """验证在 on_task 回调栈内调用 destroy() 不会 UAF 或崩溃，且后续状态已重置。"""
        peer, _client_id = self.connect_peer()

        def destroy_in_cb(_cid, env):
            if env.flag == 7002:
                self.host.destroy()

        self.on_task_hook = destroy_in_cb
        peer.send(pack_wire(MESSAGE_REQUEST, 57, flag=7002, payload=b"bye"))
        self.assertTrue(self.poll_until(lambda: any(e.flag == 7002 for _, e in self.tasks)))
        self.assertIsNone(self.host.host_info())

    def test_oversized_reply_fallback_cancel_revocation_and_cross_thread_close(self):
        """验证超限回复保留资格可改发错误、入站取消撤销回复资格、无 65536 淘汰上限及跨线程 close_client 唤醒 task_sync。"""
        peer, cid = self.connect_peer()
        peer_alive, cid_alive = self.connect_peer()

        # 1. 回复 64 MiB 载荷（加 48B 头超整帧上限）失败后，仍可改发小型 reply_error
        oversized_outcomes = []

        def oversized_hook(client_id, env):
            if env.flag == 8201:
                big = bytes(64 * 1024 * 1024)
                r1 = self.host.reply(ReplyOptions(client_id, env.id, payload=big, seq=env.seq))
                r2 = self.host.reply_error(ReplyOptions(client_id, env.id, payload=b"too-large", seq=env.seq))
                oversized_outcomes.extend([r1, r2])

        self.on_task_hook = oversized_hook
        peer.send(pack_wire(MESSAGE_REQUEST, 201, ctrl=int(EnvelopeCtrl.EXPECT_REPLY), flag=8201, payload=b"q"))
        self.assertTrue(self.poll_until(lambda: len(oversized_outcomes) == 2))
        self.assertEqual(oversized_outcomes, [False, True])
        err_reply = unpack_wire(peer.receive())
        self.assertEqual(err_reply["type"], MESSAGE_RESPONSE)
        self.assertEqual(err_reply["id"], 201)
        self.assertTrue((err_reply["ctrl"] & int(EnvelopeCtrl.ERROR)) != 0)
        self.assertEqual(err_reply["payload"], b"too-large")

        # 2. 入站 CANCEL 撤销对应待回复资格，后续 reply 返回 False
        self.on_task_hook = None
        peer.send(pack_wire(MESSAGE_REQUEST, 203, ctrl=int(EnvelopeCtrl.EXPECT_REPLY), flag=8202, payload=b"c"))
        self.assertTrue(self.poll_until(lambda: any(e.id == 203 for _, e in self.tasks)))
        peer.send(pack_wire(MESSAGE_CANCEL, 203))
        self.assertTrue(self.poll_until(lambda: any(e.id == 203 for _, e in self.cancels)))
        self.assertFalse(self.host.reply(ReplyOptions(cid, 203, payload=b"late")))

        # 3. 跨线程 close_client 唤醒阻塞在 task_sync 中的主线程，且不影响另一存活连接
        def close_from_bg():
            time.sleep(0.05)
            self.assertTrue(self.host.close_client(cid))

        closer = threading.Thread(target=close_from_bg)
        closer.start()
        sync_res = self.host.task_sync(TaskOptions(client_id=cid, flag=8203, payload=b"hang"))
        closer.join(3)
        self.assertFalse(closer.is_alive())
        self.assertIsNone(sync_res)
        self.assertTrue(self.poll_until(lambda: cid in self.closed))

        self.assertGreater(self.host.task(TaskOptions(client_id=cid_alive, flag=8204, payload=b"still-up")), 0)
        alive_msg = unpack_wire(peer_alive.receive())
        self.assertEqual((alive_msg["flag"], alive_msg["payload"]), (8204, b"still-up"))

    def test_no_65536_pending_inbound_eviction(self):
        """验证同一连接超过 65,536 条未回复入站 EXPECT_REPLY 请求时，第 1 条仍保留回复资格。"""
        peer, cid = self.connect_peer()
        total = 65537
        batch = []
        for idx in range(total):
            req_id = idx * 2 + 1
            batch.append(pack_wire(MESSAGE_REQUEST, req_id, ctrl=int(EnvelopeCtrl.EXPECT_REPLY), flag=8300))
            if len(batch) >= 2048:
                peer.send_raw_batch(b"".join(batch)) if hasattr(peer, "send_raw_batch") else [peer.send(f) for f in batch]
                batch.clear()
        if batch:
            [peer.send(f) for f in batch]
        self.assertTrue(self.poll_until(lambda: len(self.tasks) >= total, timeout=10.0))
        self.assertTrue(self.host.reply(ReplyOptions(cid, 1, payload=b"first")))
        self.assertTrue(self.host.reply(ReplyOptions(cid, 3, payload=b"second")))
        self.assertTrue(self.host.reply(ReplyOptions(cid, total * 2 - 1, payload=b"last")))
        self.assertFalse(self.host.reply(ReplyOptions(cid, 1, payload=b"dup")))
        got = [unpack_wire(peer.receive()) for _ in range(3)]
        self.assertEqual([(m["id"], m["payload"]) for m in got], [(1, b"first"), (3, b"second"), (total * 2 - 1, b"last")])

    def test_unhandled_expect_reply_and_outbound_cancel_revocation(self):
        """验证无处理器时自动回传 ERROR，以及宿主发送 CANCEL 后同键 reply 返回 False。"""
        peer, cid = self.connect_peer()

        # 1. 宿主收到 EXPECT_REPLY 后先发送 CANCEL，再调用 reply 应返回 False
        peer.send(pack_wire(MESSAGE_REQUEST, 301, ctrl=int(EnvelopeCtrl.EXPECT_REPLY), flag=8401, payload=b"c"))
        self.assertTrue(self.poll_until(lambda: any(e.id == 301 for _, e in self.tasks)))
        self.assertTrue(self.host.cancel(CancelOptions(client_id=cid, task_id=301)))
        cancel_wire = unpack_wire(peer.receive())
        self.assertEqual((cancel_wire["type"], cancel_wire["id"]), (MESSAGE_CANCEL, 301))
        self.assertFalse(self.host.reply(ReplyOptions(cid, 301, payload=b"after-cancel")))

        # 2. 移除全部监听器后，EXPECT_REPLY 请求自动回传 RESPONSE | ERROR ("No handler registered")
        self.assertTrue(self.host.off(self.listener_id))
        peer.send(pack_wire(MESSAGE_REQUEST, 303, ctrl=int(EnvelopeCtrl.EXPECT_REPLY), flag=8402, payload=b"x"))
        self.host.poll()
        deadline = time.monotonic() + 2.0
        err_wire = None
        while time.monotonic() < deadline:
            self.host.poll()
            try:
                peer.socket.settimeout(0.02)
                err_wire = unpack_wire(peer.receive())
                break
            except (TimeoutError, socket.timeout):
                continue
        peer.socket.settimeout(1.5)
        self.assertIsNotNone(err_wire)
        self.assertEqual(err_wire["type"], MESSAGE_RESPONSE)
        self.assertEqual(err_wire["id"], 303)
        self.assertTrue((err_wire["ctrl"] & int(EnvelopeCtrl.ERROR)) != 0)
        self.assertIn(b"No handler registered", err_wire["payload"])


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]] + sys.argv[2:], verbosity=2)
