"""Serial connection to Node B (or the simulator): JSON-line reader thread plus request/response.

Node B emits one JSON object per line; anything else (ROM bootloader output, partial lines after a
reset) is counted and ignored. Commands are text lines prefixed with "#<id>" so their responses can
be matched even while telemetry is streaming.
"""

from __future__ import annotations

import itertools
import json
import queue
import threading
import time
from collections.abc import Callable
from typing import Any

import serial

Message = dict[str, Any]


class GatewayLink:
    def __init__(self, port: str, baud: int = 115200) -> None:
        self.port = port
        self.ser = serial.Serial(port, baud, timeout=0.1)
        # Opening the port toggles DTR/RTS on most USB-UART bridges, which resets the ESP32: that is
        # fine (we want a fresh boot line), the reader simply skips the bootloader chatter.
        self.non_json_lines = 0
        self.bad_json_lines = 0
        self._ids = itertools.count(1)
        self._pending: dict[int, queue.Queue[Message]] = {}
        self._lock = threading.Lock()
        self._listeners: list[Callable[[Message], None]] = []
        self._stop = threading.Event()
        self._reader = threading.Thread(target=self._read_loop, name="tb-serial-rx", daemon=True)
        self._reader.start()

    # ------------------------------------------------------------------ lifecycle
    def close(self) -> None:
        self._stop.set()
        self._reader.join(timeout=1)
        self.ser.close()

    def __enter__(self) -> "GatewayLink":
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    # ------------------------------------------------------------------ listeners
    def subscribe(self, fn: Callable[[Message], None]) -> Callable[[], None]:
        """Call fn(msg) for every JSON line (from the reader thread). Returns an unsubscribe function."""
        with self._lock:
            self._listeners.append(fn)

        def unsubscribe() -> None:
            with self._lock:
                if fn in self._listeners:
                    self._listeners.remove(fn)

        return unsubscribe

    # ------------------------------------------------------------------ commands
    def send_raw(self, line: str) -> None:
        self.ser.write((line.strip() + "\n").encode())
        self.ser.flush()

    def request(self, command: str, timeout: float = 3.0) -> Message:
        """Send a command and wait for its {"type":"resp"} line. Raises TimeoutError."""
        rid = next(self._ids)
        q: queue.Queue[Message] = queue.Queue(maxsize=1)
        with self._lock:
            self._pending[rid] = q
        try:
            self.send_raw(f"#{rid} {command}")
            return q.get(timeout=timeout)
        except queue.Empty:
            raise TimeoutError(f"no response to {command!r} within {timeout}s") from None
        finally:
            with self._lock:
                self._pending.pop(rid, None)

    # ------------------------------------------------------------------ reader
    def _read_loop(self) -> None:
        buf = b""
        while not self._stop.is_set():
            try:
                chunk = self.ser.read(4096)
            except (serial.SerialException, OSError):
                if self._stop.is_set():
                    return
                time.sleep(0.2)
                continue
            if not chunk:
                continue
            buf += chunk
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                self._handle_line(raw.decode(errors="replace").strip())
            if len(buf) > 8192:  # garbage without newlines (wrong baud): don't grow forever
                buf = b""

    def _handle_line(self, line: str) -> None:
        if not line:
            return
        if not line.startswith("{"):
            self.non_json_lines += 1
            return
        try:
            msg = json.loads(line)
        except json.JSONDecodeError:
            self.bad_json_lines += 1
            return
        msg.setdefault("_rx", time.time())
        if msg.get("type") == "resp":
            with self._lock:
                q = self._pending.get(msg.get("id"))
            if q is not None:
                q.put_nowait(msg)
        with self._lock:
            listeners = list(self._listeners)
        for fn in listeners:
            try:
                fn(msg)
            except Exception:  # a broken listener must not kill the reader
                pass


class Recorder:
    """Thread-safe buffer of messages with blocking wait_for(), used by scenarios and the monitor."""

    def __init__(self, link: GatewayLink) -> None:
        self._msgs: list[Message] = []
        self._cv = threading.Condition()
        self._unsub = link.subscribe(self._on_msg)

    def _on_msg(self, msg: Message) -> None:
        with self._cv:
            self._msgs.append(msg)
            self._cv.notify_all()

    def close(self) -> None:
        self._unsub()

    def mark(self) -> int:
        with self._cv:
            return len(self._msgs)

    def since(self, mark: int, type_: str | None = None) -> list[Message]:
        with self._cv:
            return [m for m in self._msgs[mark:] if type_ is None or m.get("type") == type_]

    def wait_for(self, pred: Callable[[Message], bool], timeout: float, mark: int | None = None) -> Message | None:
        """Block until a message after `mark` satisfies pred, or timeout. Returns it or None."""
        deadline = time.monotonic() + timeout
        idx = self.mark() if mark is None else mark
        with self._cv:
            while True:
                while idx < len(self._msgs):
                    m = self._msgs[idx]
                    idx += 1
                    if pred(m):
                        return m
                left = deadline - time.monotonic()
                if left <= 0:
                    return None
                self._cv.wait(left)
