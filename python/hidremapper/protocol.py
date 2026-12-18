import binascii
import struct
from . import telemetry as tm

BAUD = 460800
MAGIC = b'\xa5\x5a'
PING, MOVE, DOWN, UP, WHEEL, RELEASE, SCALE = range(1, 8)
VELOCITY, CONNECT = 8, 9
DEVICE_TIME, TELEMETRY = 10, 11
MAX_SPEED = 20_000
MAX_ACCEL = 10_000_000
MAX_TTL = 0.1
SCALE_UNIT = 1000
SCALE_MAX = 32767 / SCALE_UNIT
ACCEPTED, DONE, ERROR, PONG = range(0x80, 0x84)
ERROR_NAMES = {1: 'BAD_CRC', 2: 'BAD_COMMAND', 3: 'BAD_ARGUMENT',
               4: 'NOT_READY', 5: 'QUEUE_FULL', 6: 'SEQUENCE_CONFLICT',
               7: 'LINK_TIMEOUT', 8: 'STALE_COMMAND'}


def packet(op, sequence, a=0, b=0):
    head = struct.pack('<2sBBIhhH', MAGIC, 1, op, sequence, a, b, 0)
    return head + struct.pack('<H', binascii.crc_hqx(head[2:], 0xffff))


def telemetry_packet(op, sequence, after):
    head = struct.pack('<2sBBI', MAGIC, 1, op, sequence) + after.to_bytes(6, 'little')
    return head + struct.pack('<H', binascii.crc_hqx(head[2:], 0xffff))


def velocity_packet(sequence, session, vx, vy, ttl_us, max_accel):
    head = struct.pack('<2sBBIffIfIH', MAGIC, 2, VELOCITY, sequence,
                       vx, vy, ttl_us, max_accel, session, 0)
    return head + struct.pack('<H', binascii.crc_hqx(head[2:], 0xffff))


class Decoder:
    """Ignore ASCII diagnostics and resynchronize after damaged binary frames."""
    def __init__(self):
        self.buffer = bytearray()

    def feed(self, data):
        self.buffer.extend(data)
        replies = []
        while True:
            start = self.buffer.find(MAGIC)
            if start < 0:
                self.buffer[:] = self.buffer[-1:] if self.buffer[-1:] == MAGIC[:1] else b''
                break
            del self.buffer[:start]
            if len(self.buffer) < 16:
                break
            if self.buffer[2] == 3 and self.buffer[3] in (DEVICE_TIME, TELEMETRY):
                if len(self.buffer) < tm.HEADER.size:
                    break
                count = tm.HEADER.unpack_from(self.buffer)[-2]
                if count > tm.PAGE_SIZE:
                    del self.buffer[0]
                    continue
                size = tm.HEADER.size + count * tm.ROW.size + 2
                if len(self.buffer) < size:
                    break
                frame = bytes(self.buffer[:size])
                if binascii.crc_hqx(frame[2:-2], 0xffff) != int.from_bytes(frame[-2:], 'little'):
                    del self.buffer[0]
                    continue
                del self.buffer[:size]
                seq = struct.unpack_from('<I', frame, 4)[0]
                replies.append((frame[3], seq, 0, 0, tm.Page.decode(frame)))
                continue
            frame = bytes(self.buffer[:16])
            crc = struct.unpack_from('<H', frame, 14)[0]
            if frame[2] != 1 or binascii.crc_hqx(frame[2:14], 0xffff) != crc:
                del self.buffer[0]
                continue
            del self.buffer[:16]
            op, seq, error, queued, info = struct.unpack_from('<BIHHH', frame, 3)
            if op in (ACCEPTED, DONE, ERROR, PONG):
                replies.append((op, seq, error, queued, info))
        return replies
