"""Ordered commands, completion acknowledgments and background heartbeat.

Timed-out motion is NEVER automatically resent: its execution may be unknown.
"""
from collections import deque
import math
import numbers
import secrets
import threading
import time

import serial
from serial.tools.list_ports import comports
from . import protocol as p
from . import telemetry as tm


class CommandError(RuntimeError):
    def __init__(self, message, *, code=None):
        super().__init__(message)
        self.code = code


class CommandTimeout(TimeoutError):
    pass


class Ticket:
    def __init__(self, sequence, timeout):
        self.sequence, self.timeout = sequence, timeout
        self.accepted = False
        self.response = None
        self.error = None
        self.event = threading.Event()

    def wait(self, timeout=None):
        if not self.event.wait(self.timeout if timeout is None else timeout):
            raise CommandTimeout(f'Command {self.sequence}: completion unknown; not retried')
        if self.error:
            raise self.error
        return self.response


def integer(value, minimum, maximum, name):
    if isinstance(value, bool) or not isinstance(value, numbers.Integral):
        raise TypeError(f'{name} must be an integer')
    if not minimum <= value <= maximum:
        raise ValueError(f'{name} must be between {minimum} and {maximum}')
    return int(value)


class MouseController:
    """Control the mouse output of the board, preserving physical mouse input.

Default calls wait for USB transfer completion. For queued operation use
``move(dx, dy, wait=False)`` followed by ``flush()``. Up to 16 commands are
outstanding; the sender waits for the oldest completion before adding more.
Use a context manager so software-held buttons are released on exit.
"""
    def __init__(self, port=None, *, timeout=2.0):
        if port is None:
            ports = [x.device for x in comports() if (x.vid, x.pid) in ((0x1a86, 0x7523), (0xcafe, 0x4d11))]
            if len(ports) != 1:
                raise ValueError(f'Specify port explicitly; CTRL candidates: {ports}')
            port = ports[0]
        self.port, self.timeout = port, timeout
        self._serial = serial.Serial(port, p.BAUD, timeout=.01, write_timeout=1)
        self._serial.reset_input_buffer()
        self._lock = threading.Lock()
        self._telemetry_lock = threading.Lock()
        self._cursor = None
        self._api_lock = threading.RLock()
        self._pending = {}
        self._outstanding = deque()
        self._velocity_outstanding = deque()
        self._velocity_session = None
        self._sequence = secrets.randbelow(0x7fffffff) + 1
        self._running = True
        self._failure = None
        self._reader = threading.Thread(target=self._read_loop, name='hid-ctrl', daemon=True)
        self._reader.start()
        try:
            # Firmware labels are informational. Try the CTRL interface even
            # when the firmware version is unknown; command replies determine
            # whether the interface works.
            self.ping()
            try:
                # Capability negotiation, not a firmware-version restriction.
                # A new session stops any correction left by a previous client.
                self._velocity_session = self._send(p.CONNECT).wait()['sequence']
            except CommandError as error:
                if error.code != 2:
                    raise
        except BaseException:
            self._running = False
            self._reader.join(timeout=2)
            self._serial.close()
            raise

    def _send(self, op, a=0, b=0, *, velocity=None):
        with self._lock:
            if not self._running:
                raise CommandError(f'CTRL connection unavailable: {self._failure or "closed"}')
            if self._sequence >= 0xffffffff:
                raise CommandError('Sequence space exhausted; reconnect')
            sequence = self._sequence
            self._sequence += 1
            ticket = Ticket(sequence, self.timeout)
            self._pending[sequence] = ticket
            try:
                if op in (p.DEVICE_TIME, p.TELEMETRY):
                    data = p.telemetry_packet(op, sequence, a)
                elif velocity is not None:
                    data = p.velocity_packet(sequence, self._velocity_session, *velocity)
                else:
                    data = p.packet(op, sequence, a, b)
                if self._serial.write(data) != len(data):
                    raise CommandError('Incomplete UART write; execution unknown')
            except BaseException:
                self._pending.pop(sequence, None)
                raise
            return ticket

    def _fail_all(self, error):
        self._failure = error
        with self._lock:
            for ticket in self._pending.values():
                ticket.error = error
                ticket.event.set()
            self._pending.clear()

    def _read_loop(self):
        decoder = p.Decoder()
        last_heartbeat = time.monotonic()
        heartbeat = None
        try:
            while self._running:
                data = self._serial.read(max(1, self._serial.in_waiting))
                for op, sequence, error, queued, info in decoder.feed(data):
                    with self._lock:
                        ticket = self._pending.get(sequence)
                        if ticket is None:
                            continue
                        if op == p.ACCEPTED:
                            ticket.accepted = True
                            continue
                        if op == p.ERROR:
                            ticket.error = CommandError(
                                f'Command {sequence}: {p.ERROR_NAMES.get(error, error)}', code=error)
                        if op in (p.DEVICE_TIME, p.TELEMETRY):
                            ticket.response = info
                        else:
                            ticket.response = dict(sequence=sequence, queued=queued,
                                ready=bool(info & 1), version=f'1.2.{(info >> 4) & 15}' if info & 0xff00 == 0x1200 else None,
                                firmware_info=info if op == p.PONG else None,
                                completed=op == p.DONE)
                        self._pending.pop(sequence)
                        ticket.event.set()
                now = time.monotonic()
                if now-last_heartbeat >= .5:
                    if heartbeat is not None and not heartbeat.event.is_set():
                        if now-last_heartbeat > 2:
                            raise CommandTimeout('CTRL heartbeat lost')
                    else:
                        heartbeat = self._send(p.PING)
                        last_heartbeat = now
        except Exception as error:
            if self._running:
                self._fail_all(error)
                self._running = False

    def _command(self, op, a=0, b=0, *, wait=True):
        with self._api_lock:
            while len(self._outstanding) >= 16:
                self._outstanding.popleft().wait()
            ticket = self._send(op, a, b)
            self._outstanding.append(ticket)
            if wait:
                result = ticket.wait()
                self._outstanding.remove(ticket)
                return result
            return ticket

    def ping(self):
        return self._send(p.PING).wait()

    def _read_page(self, op, after=0):
        ticket = self._send(op, after)
        try:
            return ticket.wait()
        except CommandTimeout:
            with self._lock:
                self._pending.pop(ticket.sequence, None)
            raise

    def getDeviceTime(self):
        """Return device uptime in microseconds at request processing."""
        with self._telemetry_lock:
            return self._read_page(p.DEVICE_TIME).now

    def getTelemetryStatus(self):
        """Inspect the history without moving the default read cursor."""
        with self._telemetry_lock:
            page = self._read_page(p.DEVICE_TIME)
            after = page.connected if self._cursor is None else self._cursor
            oldest = max(1, page.latest - page.capacity + 1)
            return dict(timestamp_us=page.now, capacity=page.capacity,
                        oldest_sequence=oldest, latest_sequence=page.latest,
                        available=min(page.capacity, page.latest - after),
                        dropped=max(0, oldest - 1 - after))

    def getTelemetry(self, after_sequence=None):
        """Read closed 1 ms intervals. Explicit reads leave the default cursor alone."""
        if after_sequence is not None:
            after_sequence = integer(after_sequence, 0, tm.SINCE_CONNECT - 1, 'after_sequence')
        with self._telemetry_lock:
            after = self._cursor if after_sequence is None else after_sequence
            batch = tm.read_batch(lambda seq: self._read_page(p.TELEMETRY, seq), after)
            if after_sequence is None:
                self._cursor = batch.last_sequence
            return batch

    def flush(self):
        with self._api_lock:
            while self._outstanding:
                self._outstanding.popleft().wait()
            while self._velocity_outstanding:
                self._velocity_outstanding.popleft().wait()

    def move(self, dx, dy, *, wait=True):
        return self._command(p.MOVE, integer(dx, -32767, 32767, 'dx'),
                             integer(dy, -32767, 32767, 'dy'), wait=wait)

    def setMouseScale(self, factor, *, wait=True):
        """Set physical X/Y gain (0..32.767, rounded to 0.001; default 1).

        Persists until changed or the board restarts, including after close().
        Does not scale move(), buttons or wheels. DONE means the setting applied.
        """
        if isinstance(factor, bool) or not isinstance(factor, numbers.Real):
            raise TypeError('factor must be a real number')
        if not 0 <= factor <= p.SCALE_MAX or not math.isfinite(factor):
            raise ValueError(f'factor must be finite and between 0 and {p.SCALE_MAX}')
        return self._command(p.SCALE, round(float(factor) * p.SCALE_UNIT), wait=wait)

    def set_velocity(self, vx, vy, t, max_accel=100_000, wait=True):
        """Replace physical-board correction velocity in counts/s, for t seconds.

        Acceleration (counts/s**2) is shared by the X/Y vector; deceleration is
        immediate. wait=True waits for application, never for the duration.
        set_velocity(0, 0, 0) stops and discards pending correction. Physical
        mouse scaling does not apply. move() stops velocity on the board.
        """
        values = (vx, vy, t, max_accel)
        if any(isinstance(v, bool) or not isinstance(v, numbers.Real) for v in values):
            raise TypeError('vx, vy, t and max_accel must be real numbers')
        if not isinstance(wait, bool):
            raise TypeError('wait must be a bool')
        if not (-p.MAX_SPEED <= vx <= p.MAX_SPEED and -p.MAX_SPEED <= vy <= p.MAX_SPEED
                and 0 <= t <= p.MAX_TTL and 0 < max_accel <= p.MAX_ACCEL):
            raise ValueError('velocity, duration or acceleration is outside the supported range')
        vx, vy, t, max_accel = map(float, values)
        if not all(math.isfinite(v) for v in (vx, vy, t, max_accel)) or math.hypot(vx, vy) > p.MAX_SPEED:
            raise ValueError(f'velocity magnitude must be at most {p.MAX_SPEED} counts/s; inputs must be finite')
        ttl_us = math.floor(t * 1_000_000)
        stop = vx == 0 and vy == 0
        if not stop and ttl_us == 0:
            raise ValueError('nonzero velocity requires t >= 0.000001 seconds')
        if self._velocity_session is None:
            raise CommandError('Firmware does not support velocity control', code=2)
        with self._api_lock:
            while not stop and self._velocity_outstanding and self._velocity_outstanding[0].event.is_set():
                self._velocity_outstanding.popleft().wait()
            # Never wait for old acknowledgments before sending a newer target.
            # Bound transport backlog; stop remains available under congestion.
            if len(self._velocity_outstanding) >= 16 and not stop:
                raise CommandError('Too many unacknowledged velocity updates; new target was not sent')
            ticket = self._send(p.VELOCITY, velocity=(vx, vy, ttl_us, max_accel))
            self._velocity_outstanding.append(ticket)
            if wait:
                result = ticket.wait()
                self._velocity_outstanding.remove(ticket)
                return result
            return ticket

    def buttonDown(self, button, *, wait=True):
        return self._command(p.DOWN, integer(button, 1, 16, 'button'), wait=wait)

    def buttonUp(self, button, *, wait=True):
        return self._command(p.UP, integer(button, 1, 16, 'button'), wait=wait)

    def lClickDown(self, *, wait=True): return self.buttonDown(1, wait=wait)
    def lClickUp(self, *, wait=True): return self.buttonUp(1, wait=wait)
    def rClickDown(self, *, wait=True): return self.buttonDown(2, wait=wait)
    def rClickUp(self, *, wait=True): return self.buttonUp(2, wait=wait)
    def mClickDown(self, *, wait=True): return self.buttonDown(3, wait=wait)
    def mClickUp(self, *, wait=True): return self.buttonUp(3, wait=wait)

    def wheel(self, vertical, horizontal=0, *, wait=True):
        return self._command(p.WHEEL, integer(vertical, -127, 127, 'vertical'),
                             integer(horizontal, -127, 127, 'horizontal'), wait=wait)

    def releaseAll(self, *, wait=True):
        return self._command(p.RELEASE, wait=wait)

    def close(self):
        if self._serial.is_open:
            try:
                if self._running:
                    try:
                        try:
                            if self._velocity_session is not None:
                                self.set_velocity(0, 0, 0)
                        finally:
                            self.flush()
                    finally:
                        self.releaseAll()
            finally:
                self._running = False
                self._reader.join(timeout=2)
                self._serial.close()

    def __enter__(self): return self

    def __exit__(self, exc_type, exc, tb):
        try:
            self.close()
        except Exception:
            if exc_type is None:
                raise
