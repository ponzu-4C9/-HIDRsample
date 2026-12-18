"""Binary telemetry pages. All times are in device microseconds since boot."""
import struct
from typing import NamedTuple

HEADER = struct.Struct('<2sBBIQQQHH')
ROW = struct.Struct('<hhhhiiIHH')
PAGE_SIZE = 40
SINCE_CONNECT = (1 << 48) - 1


class TelemetryRecord(NamedTuple):
    timestamp_us: int
    sequence: int
    raw_dx: int
    raw_dy: int
    physical_dx: int
    physical_dy: int
    correction_dx: int
    correction_dy: int
    output_dx: int
    output_dy: int
    command_id: int
    ports: int
    reports: int


class TelemetryBatch(list):
    """List of records plus the number of overwritten intervals and resume cursor."""
    def __init__(self, after):
        super().__init__()
        self.dropped = 0
        self.last_sequence = after


class Page(NamedTuple):
    now: int
    connected: int
    first: int
    capacity: int
    data: bytes

    @classmethod
    def decode(cls, frame):
        _, _, _, _, now, connected, first, _, capacity = HEADER.unpack_from(frame)
        return cls(now, connected, first, capacity, frame[HEADER.size:-2])

    @property
    def latest(self):
        return self.now // 1000

    def records(self):
        for seq, row in enumerate(ROW.iter_unpack(self.data), self.first):
            rx, ry, px, py, x, y, command, ports, reports = row
            yield TelemetryRecord(seq * 1000, seq, rx, ry, px, py, x-px, y-py,
                                  x, y, command, ports, reports)


def read_batch(fetch, after):
    """Bound each read to the closed intervals visible in the first page."""
    page = fetch(SINCE_CONNECT if after is None else after)
    batch = TelemetryBatch(page.connected if after is None else after)
    end = page.latest
    if batch.last_sequence > end:
        raise ValueError('after_sequence is ahead of device time')
    while batch.last_sequence < end:
        if page.first <= batch.last_sequence or not page.data:
            raise ValueError('Inconsistent device telemetry cursor')
        batch.dropped += min(page.first - 1, end) - batch.last_sequence
        batch.last_sequence = min(page.first - 1, end)
        for record in page.records():
            if record.sequence > end:
                break
            batch.append(record)
            batch.last_sequence = record.sequence
        if batch.last_sequence < end:
            page = fetch(batch.last_sequence)
    return batch
