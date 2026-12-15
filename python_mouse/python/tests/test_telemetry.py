"""Wire compatibility, recording gaps and non-destructive replay."""
import binascii
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from hidremapper import MouseController, CommandTimeout
from hidremapper import protocol as p, telemetry as tm


def page(first, n, now=4500):
    sample = tm.ROW.pack(-5, 6, -2, 3, 1, -4, 42, 2, 1)
    return tm.Page(now, 1, first, 4095, sample * n)


def frame(data):
    header = tm.HEADER.pack(p.MAGIC, 3, p.TELEMETRY, 11, data.now, data.connected,
                            data.first, len(data.data) // tm.ROW.size, data.capacity)
    body = header + data.data
    return body + struct.pack('<H', binascii.crc_hqx(body[2:], 0xffff))


class TelemetryTests(unittest.TestCase):
    def test_fragmented_binary_and_legacy_replies(self):
        expected = page(2, 3)
        message = frame(expected)
        bad = message[:-1] + bytes([message[-1] ^ 1])
        decoder = p.Decoder()
        parsed = []
        for byte in b'ST hello\r\n' + bad + message + p.packet(p.DONE, 12):
            parsed.extend(decoder.feed(bytes([byte])))
        self.assertEqual(parsed, [(p.TELEMETRY, 11, 0, 0, expected), (p.DONE, 12, 0, 0, 0)])
        r = next(expected.records())
        self.assertEqual((r.timestamp_us, r.correction_dx, r.correction_dy), (2000, 3, -7))
        self.assertEqual((r.raw_dx, r.physical_dx, r.command_id, r.ports), (-5, -2, 42, 2))

    def test_snapshot_does_not_chase_new_data(self):
        pages = {tm.SINCE_CONNECT: page(2, 1), 2: page(3, 6, 8200)}
        batch = tm.read_batch(pages.get, None)
        self.assertEqual([x.sequence for x in batch], [2, 3, 4])
        self.assertEqual((batch.dropped, batch.last_sequence), (0, 4))

    def test_overwrite_and_empty(self):
        batch = tm.read_batch(lambda _: page(4, 1), 1)
        self.assertEqual((batch.dropped, batch.last_sequence), (2, 4))
        self.assertEqual(tm.read_batch(lambda _: page(5, 0), 4), [])
        with self.assertRaises(ValueError):
            tm.read_batch(lambda _: page(6, 0), 5)

    def test_cursor_after_timeout_and_replay(self):
        mouse = MouseController.__new__(MouseController)
        import threading
        mouse._telemetry_lock = threading.Lock()
        mouse._cursor = 1
        with patch.object(mouse, '_read_page', side_effect=[page(2, 1), CommandTimeout(),
                                                            page(2, 3), page(3, 2, 4500)]):
            with self.assertRaises(CommandTimeout):
                mouse.getTelemetry()
            self.assertEqual(mouse._cursor, 1)
            self.assertEqual(len(mouse.getTelemetry()), 3)
            self.assertEqual(len(mouse.getTelemetry(after_sequence=2)), 2)
            self.assertEqual(mouse._cursor, 4)

    def test_long_uptime(self):
        seq = (1 << 32) + 9
        packet = p.telemetry_packet(p.TELEMETRY, 3, seq)
        self.assertEqual(int.from_bytes(packet[8:14], 'little'), seq)
        self.assertEqual(len(packet), 16)
        row = next(page(seq, 1, seq*1000).records())
        self.assertEqual(row.timestamp_us, seq*1000)

