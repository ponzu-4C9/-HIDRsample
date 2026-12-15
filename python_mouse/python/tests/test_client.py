"""Exercise the real reader/decoder with a simulated serial device, no hardware."""
import binascii
from pathlib import Path
import queue
import struct
import sys
import unittest
import time
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from hidremapper import MouseController, CommandError, CommandTimeout
from hidremapper import protocol as p


class SerialDevice:
    def __init__(self, info, ping_error=None, silent=False, move_error=None, connect_error=None, hold_velocity=False):
        self.info = info
        self.ping_error = ping_error
        self.move_error = move_error
        self.silent = silent
        self.connect_error = connect_error
        self.hold_velocity = hold_velocity
        self.packets = []
        self.rx = queue.Queue()
        self.commands = []
        self.is_open = True

    @property
    def in_waiting(self):
        return self.rx.qsize()

    def reset_input_buffer(self):
        while not self.rx.empty():
            self.rx.get_nowait()

    def read(self, count):
        try:
            data = bytearray([self.rx.get(timeout=0.005)])
        except queue.Empty:
            return b""
        while len(data) < count:
            try:
                data.append(self.rx.get_nowait())
            except queue.Empty:
                break
        return bytes(data)

    def write(self, data):
        self.packets.append(bytes(data))
        if data[2] == 2:
            _, _, op, seq, a, b, ttl, accel, session, reserved = struct.unpack('<2sBBIffIfIH', data[:30])
            assert len(data) == 32 and reserved == 0
            assert binascii.crc_hqx(data[2:30], 0xffff) == struct.unpack_from('<H',data,30)[0]
        else:
            _, _, op, seq, a, b, _ = struct.unpack("<2sBBIhhH", data[:14])
        self.commands.append((op, a, b))
        if self.silent or (self.hold_velocity and op == p.VELOCITY and (a or b)):
            return len(data)
        error = (self.ping_error if op == p.PING else self.move_error if op == p.MOVE
                 else self.connect_error if op == p.CONNECT else None)
        reply_op = p.ERROR if error else p.PONG if op == p.PING else p.DONE
        info = self.info if reply_op == p.PONG else 0
        head = struct.pack("<2sBBIHHH", p.MAGIC, 1, reply_op, seq, error or 0, 0, info)
        reply = head + struct.pack("<H", binascii.crc_hqx(head[2:], 0xffff))
        for byte in reply:
            self.rx.put(byte)
        return len(data)

    def close(self):
        self.is_open = False


class FirmwareCompatibilityTests(unittest.TestCase):
    def test_detect_both_board_generations(self):
        from types import SimpleNamespace
        ports = [SimpleNamespace(device='COM5', vid=0x1a86, pid=0x7523),
                 SimpleNamespace(device='COM10', vid=0xcafe, pid=0x4d11)]
        for port in ports:
            with patch('hidremapper.client.comports', return_value=[port]), \
                 patch('hidremapper.client.serial.Serial', return_value=SerialDevice(0x1251)):
                with MouseController() as mouse:
                    self.assertEqual(mouse.port, port.device)
        with patch('hidremapper.client.comports', return_value=ports):
            with self.assertRaises(ValueError):
                MouseController()

    def test_velocity_units_application_ack_and_exit_stop(self):
        device = SerialDevice(0x1251)
        with patch('hidremapper.client.serial.Serial', return_value=device):
            with MouseController('SIMULATED', timeout=.2) as mouse:
                start = time.monotonic()
                self.assertTrue(mouse.set_velocity(2000, -500, .1)['completed'])
                self.assertLess(time.monotonic()-start, .08)
                ticket = mouse.set_velocity(5.5, 2.5, .05, max_accel=123456, wait=False)
                mouse.flush(); self.assertTrue(ticket.wait()['completed'])
                velocity = [raw for raw in device.packets if raw[2] == 2]
                fields = struct.unpack('<2sBBIffIfIH', velocity[0][:30])
                self.assertEqual(fields[4:8], (2000, -500, 100000, 100000))
                self.assertEqual(fields[8], mouse._velocity_session)
                self.assertEqual(struct.unpack_from('<I', velocity[1],16)[0], 50000)
        self.assertEqual(device.commands[0][0], p.PING)
        self.assertEqual(device.commands[1][0], p.CONNECT)
        self.assertEqual(device.commands[-2:], [(p.VELOCITY,0,0), (p.RELEASE,0,0)])

    def test_velocity_validation_and_legacy_capability(self):
        device = SerialDevice(0x1251)
        with patch('hidremapper.client.serial.Serial', return_value=device):
            with MouseController('SIMULATED', timeout=.2) as mouse:
                for args in ((20001,0,.05), (16000,16000,.05), (1,0,0), (1,0,.100001),
                             (1,0,.0000001), (1,0,.05,0), (1,0,.05,-1),
                             (float('nan'),0,.05), (1,0,float('inf'))):
                    with self.assertRaises(ValueError): mouse.set_velocity(*args)
                with self.assertRaises(TypeError): mouse.set_velocity(True,0,.05)
                with self.assertRaises(TypeError): mouse.set_velocity(1,0,.05,wait=1)
                mouse.set_velocity(0,0,0)
        device = SerialDevice(0x1241, connect_error=2)
        with patch('hidremapper.client.serial.Serial', return_value=device):
            with MouseController('SIMULATED', timeout=.2) as mouse:
                mouse.move(1,2)
                with self.assertRaisesRegex(CommandError,'does not support'):
                    mouse.set_velocity(1,0,.05)
        self.assertFalse(any(row[0]==p.VELOCITY for row in device.commands))

    def test_velocity_nonblocking_updates_and_stop_under_congestion(self):
        device = SerialDevice(0x1251, hold_velocity=True)
        with patch('hidremapper.client.serial.Serial', return_value=device):
            mouse = MouseController('SIMULATED', timeout=.2)
            try:
                tickets = [mouse.set_velocity(i+1,0,.05,wait=False) for i in range(16)]
                self.assertEqual(len(tickets),16)
                with self.assertRaisesRegex(CommandError,'not sent'):
                    mouse.set_velocity(99,0,.05,wait=False)
                self.assertTrue(mouse.set_velocity(0,0,0)['completed'])
                self.assertEqual(device.commands[-1],(p.VELOCITY,0,0))
                # Finish simulated outstanding replies for normal teardown.
                for ticket in tickets:
                    ticket.response={'completed':True}; ticket.event.set()
            finally:
                mouse.close()

    def test_mouse_scale_encoding_validation_and_close(self):
        device = SerialDevice(0x1241)
        with patch("hidremapper.client.serial.Serial", return_value=device):
            with MouseController("SIMULATED", timeout=0.2) as mouse:
                self.assertEqual(mouse.ping()['version'], '1.2.4')
                self.assertTrue(mouse.setMouseScale(0.5)['completed'])
                ticket = mouse.setMouseScale(1.2344, wait=False)
                mouse.flush(); self.assertTrue(ticket.wait()['completed'])
                mouse.setMouseScale(0)
                mouse.setMouseScale(32.767)
                for invalid in (True, '0.5', None, complex(1, 2)):
                    with self.assertRaises(TypeError): mouse.setMouseScale(invalid)
                for invalid in (-0.1, 32.768, float('nan'), float('inf'), -float('inf')):
                    with self.assertRaises(ValueError): mouse.setMouseScale(invalid)
                mouse.move(10, -20)
        self.assertEqual([row for row in device.commands if row[0] == p.SCALE],
                         [(p.SCALE, 500, 0), (p.SCALE, 1234, 0), (p.SCALE, 0, 0), (p.SCALE, 32767, 0)])
        self.assertIn((p.MOVE, 10, -20), device.commands)
        self.assertEqual(device.commands[-1], (p.RELEASE, 0, 0))

    def test_known_and_unknown_firmware_can_connect_and_move(self):
        for info, version in ((0x1201, "1.2.0"), (0x1221, "1.2.2"),
                              (0x2301, None), (0xF001, None), (0x0001, None)):
            with self.subTest(info=hex(info)):
                device = SerialDevice(info)
                with patch("hidremapper.client.serial.Serial", return_value=device):
                    with MouseController("SIMULATED", timeout=0.2) as mouse:
                        reply = mouse.ping()
                        self.assertEqual(reply["version"], version)
                        self.assertEqual(reply["firmware_info"], info)
                        self.assertTrue(reply["ready"])
                        self.assertTrue(mouse.move(12, -4)["completed"])
                    self.assertFalse(mouse._reader.is_alive())
                self.assertIn((p.MOVE, 12, -4), device.commands)
                self.assertFalse(device.is_open)

    def test_actual_device_error_is_reported(self):
        device = SerialDevice(0x2301, ping_error=2)
        with patch("hidremapper.client.serial.Serial", return_value=device):
            with self.assertRaisesRegex(CommandError, "BAD_COMMAND"):
                MouseController("SIMULATED", timeout=0.2)
        self.assertFalse(device.is_open)

    def test_timeout_is_reported(self):
        device = SerialDevice(0x2301, silent=True)
        with patch("hidremapper.client.serial.Serial", return_value=device):
            with self.assertRaises(CommandTimeout):
                MouseController("SIMULATED", timeout=0.05)
        self.assertFalse(device.is_open)

    def test_unknown_firmware_operation_error_is_not_retried(self):
        device = SerialDevice(0x2301, move_error=2)
        with patch("hidremapper.client.serial.Serial", return_value=device):
            with self.assertRaisesRegex(CommandError, "BAD_COMMAND"):
                with MouseController("SIMULATED", timeout=0.2) as mouse:
                    mouse.move(12, -4)
        self.assertEqual(device.commands.count((p.MOVE, 12, -4)), 1)
        self.assertFalse(device.is_open)


if __name__ == "__main__":
    unittest.main()
