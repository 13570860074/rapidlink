"""通过独立进程验证 macOS / Windows 平台主循环，不调用 runtime_poll。"""
import re
import subprocess
import sys
import unittest
from pathlib import Path

import test_runtime_sdk as sdk


class PlatformDispatchTests(unittest.TestCase):
    def test_echo_and_clean_shutdown(self):
        with subprocess.Popen([sys.argv[1], "--once"], stdout=subprocess.PIPE, text=True) as host:
            try:
                banner = host.stdout.readline()
                self.assertIn(f"ABI={sdk.ABI_VERSION} Envelope={sdk.ENVELOPE_VERSION}", banner)
                port = int(re.search(r"port=(\d+)", banner).group(1))
                peer = sdk.Peer(port, expected_host_type="runtime-debug-host")
                try:
                    payload = b"\x00rapidlink\xff"
                    peer.send(sdk.pack_wire(sdk.MESSAGE_REQUEST, 42, flag=11, payload=payload,
                                            ctrl=int(sdk.EnvelopeCtrl.EXPECT_REPLY)))
                    reply = sdk.unpack_wire(peer.receive())
                    self.assertEqual((reply["type"], reply["id"], reply["payload"]),
                                     (sdk.MESSAGE_RESPONSE, 42, payload))
                finally:
                    peer.close()
                output, _ = host.communicate(timeout=5)
                self.assertEqual(host.returncode, 0)
                self.assertEqual([line.split()[0] for line in output.splitlines()], ["[Open]", "[Task]", "[Close]"])
                record = Path(sdk._TEST_RUNTIME_DIR) / "hosts" / f"{host.pid}-{port}.json"
                self.assertFalse(record.exists())
            finally:
                if host.poll() is None:
                    host.kill()


if __name__ == "__main__":
    try:
        unittest.main(argv=[sys.argv[0]])
    finally:
        sdk.tearDownModule()
