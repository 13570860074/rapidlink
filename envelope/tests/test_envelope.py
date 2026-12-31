"""Python 独立编解码器和四端共用的线格式样本。"""
import unittest
from pathlib import Path

import rapidlink_envelope as codec
from rapidlink_envelope import EnvelopeCtrl, EnvelopeHeader, EnvelopeType


class EnvelopeTest(unittest.TestCase):
    def test_vectors(self):
        rows = Path(__file__).with_name("fixtures").joinpath("v1.txt").read_text().splitlines()
        for row in rows:
            if not row or row.startswith("#"):
                continue
            name, *fields, raw = row.split()
            with self.subTest(name=name):
                wire = bytes.fromhex(raw)
                if name.startswith("!"):
                    self.assertIsNone(codec.decode(wire))
                    continue

                kind, ctrl, task_id, seq, cause, reserved, flag = map(int, fields[:-1])
                header = EnvelopeHeader(kind, task_id, flag, ctrl, seq, cause, reserved)
                payload = bytes.fromhex(fields[-1]) if fields[-1] != "-" else b""
                self.assertEqual(codec.encode(header, payload), wire)
                self.assertEqual(codec.decode(wire), (header, payload))
                self.assertEqual(codec.read_header(wire[:48]), (header, len(payload)))
                target = bytearray(48)
                self.assertEqual(codec.write_header(header, len(payload), target), 48)
                self.assertEqual(target, wire[:48])

    def test_reuse_overlap_and_offset(self):
        header = EnvelopeHeader(EnvelopeType.REQUEST, 7, ctrl=EnvelopeCtrl.SYNC | EnvelopeCtrl.EXPECT_REPLY)
        source = bytes(range(96))
        buf = bytearray(b"!" + source + bytes(48) + b"!!")
        view = memoryview(buf)[1:]
        frame = codec.encode(header, view[:96], view)
        self.assertIs(frame.obj, buf)
        self.assertEqual(frame, codec.encode(header, source))
        self.assertEqual(buf[:1] + buf[-2:], b"!!!")
        self.assertIsNone(codec.decode(view))
        decoded, payload = codec.decode(frame)
        self.assertEqual(decoded, header)
        self.assertIs(payload.obj, buf)
        buf[49] = 123
        self.assertEqual(payload[0], 123)

    def test_byte_counts_for_typed_views(self):
        header = EnvelopeHeader(EnvelopeType.STREAM, 1)
        source = memoryview(bytearray(range(8))).cast("I")
        frame = memoryview(bytearray(56)).cast("I")
        encoded = codec.encode(header, source, frame)
        self.assertIs(encoded.obj, frame.obj)
        self.assertEqual(len(encoded), 56)
        self.assertEqual(codec.decode(frame), (header, bytes(range(8))))
        self.assertEqual(codec.read_header(frame), (header, 8))

    def test_growth_and_exact_fit(self):
        header = EnvelopeHeader(EnvelopeType.REQUEST, 1)
        original = bytes(range(96))
        small = bytearray(original)
        expected = codec.encode(header, original)
        self.assertIsInstance(expected, bytearray)
        grown = codec.encode(header, small, buffer=small)
        self.assertIsInstance(grown, bytearray)
        self.assertEqual(grown, expected)
        self.assertEqual(small, original)
        frame = codec.encode(header, original, grown)
        self.assertIs(frame.obj, grown)
        self.assertEqual(frame, expected)
        self.assertIs(codec.encode(header, original, frame), frame)
        self.assertEqual(codec.encode(header, buffer=bytearray()), codec.encode(header))

    def test_validation_before_write(self):
        self.assertEqual([codec.header_size(v) for v in (0, 1, 2)], [48, 48, 0])
        header = EnvelopeHeader(EnvelopeType.REQUEST, 1)
        target = bytearray([0xAA] * 48)
        for change in (dict(version=0), dict(ctrl=8), dict(ctrl=32), dict(type=6),
                       dict(seq=-1), dict(id=1 << 64), dict(flag=1 << 32),
                       dict(causality_id=-1), dict(reserved=1 << 64)):
            with self.subTest(change=change), self.assertRaises(ValueError):
                codec.encode(header._replace(**change), b"", target)
        with self.assertRaises(TypeError):
            codec.encode(header._replace(seq=1.5), b"", target)
        with self.assertRaises(ValueError):
            codec.encode(header, b"1", memoryview(b"readonly"))
        with self.assertRaises(ValueError):
            codec.write_header(header, 0, memoryview(target)[:47])
        with self.assertRaises(ValueError):
            codec.write_header(header, 0xFFFFFFFF - 47, target)
        with self.assertRaises(ValueError):
            codec.write_header(header, 0, bytes(48))
        with self.assertRaises(ValueError):
            codec.encode(header, b"", memoryview(bytearray(96))[::2])
        self.assertEqual(target, bytes([0xAA]) * 48)
        self.assertEqual(codec.write_header(header, 0xFFFFFFFF - 48, target), 48)
        self.assertIsNone(codec.decode(target))
        self.assertEqual(codec.read_header(target), (header, 0xFFFFFFFF - 48))


if __name__ == "__main__":
    unittest.main()
