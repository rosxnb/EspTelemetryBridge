"""Reference implementation of the TB wire protocol v1.

Mirrors components/tb_protocol (C++). Both are checked against the same golden vectors in
components/tb_protocol/test/vectors.txt, so a change on one side that is not mirrored on the other
fails the test suites.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field
from enum import IntEnum

MAGIC = 0x4254
VERSION = 1
HEADER_SIZE = 16
CRC_SIZE = 2
MAX_PAYLOAD = 200
MIN_FRAME = HEADER_SIZE + CRC_SIZE
MAX_FRAME = MIN_FRAME + MAX_PAYLOAD
MAX_SAMPLES = 8
MAX_COMMAND_ARGS = 32

FLAG_ACK_REQ = 0x01
FLAG_RETRANSMIT = 0x02

SFLAG_VALID = 0x01
SFLAG_SIMULATED = 0x02
SFLAG_OVERRIDDEN = 0x04

_HEADER = struct.Struct("<HBBBBHII")  # magic, version, type, flags, node, payload_len, seq, uptime
assert _HEADER.size == HEADER_SIZE


class MsgType(IntEnum):
    DISCOVER = 0x01
    DISCOVER_REPLY = 0x02
    TELEMETRY = 0x10
    ACK = 0x11
    EVENT = 0x12
    COMMAND = 0x20


class LinkState(IntEnum):
    BOOT = 0
    PROVISIONING = 1
    WIFI_CONNECTING = 2
    DISCOVERING = 3
    LINKED = 4
    DEGRADED = 5
    ERROR = 6


class SensorId(IntEnum):
    TEMP_CHIP = 1
    ADC_MV = 2
    LIGHT_LUX = 3
    IR_PROX = 4


SENSOR_NAMES = {1: "temp_chip", 2: "adc_mv", 3: "light_lux", 4: "ir_prox"}
SENSOR_BY_NAME = {v: k for k, v in SENSOR_NAMES.items()}


class AckStatus(IntEnum):
    OK = 0
    DUPLICATE = 1
    REJECTED = 2


class EventCode(IntEnum):
    BOOT = 1
    STATE_CHANGE = 2
    SENSOR_FAULT = 3
    WIFI_LOST = 4


class CommandId(IntEnum):
    SET_PERIOD = 1
    INJECT = 2
    CLEAR_INJECT = 3
    SET_LED = 4
    SET_PROFILE = 5
    REBOOT = 6
    FORGET_WIFI = 7


class DecodeError(Exception):
    """Raised by decode_frame(); `code` matches tb::decodeErrorName() in C++."""

    def __init__(self, code: str, detail: str = "") -> None:
        super().__init__(f"{code}: {detail}" if detail else code)
        self.code = code


# --------------------------------------------------------------------------------------------
# CRC
# --------------------------------------------------------------------------------------------


def _make_table() -> list[int]:
    table = []
    for i in range(256):
        crc = i << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else (crc << 1)
        table.append(crc & 0xFFFF)
    return table


_CRC_TABLE = _make_table()


def crc16_ccitt(data: bytes, crc: int = 0xFFFF) -> int:
    """CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection)."""
    for b in data:
        crc = ((crc << 8) & 0xFFFF) ^ _CRC_TABLE[((crc >> 8) ^ b) & 0xFF]
    return crc


# --------------------------------------------------------------------------------------------
# Payloads
# --------------------------------------------------------------------------------------------


@dataclass
class Hello:
    SIZE = 12
    role: int = 0
    fw_major: int = 0
    fw_minor: int = 0
    caps: int = 0
    mac: bytes = b"\x00" * 6
    data_port: int = 0

    def encode(self) -> bytes:
        if len(self.mac) != 6:
            raise ValueError("mac must be 6 bytes")
        return struct.pack("<BBBB6sH", self.role, self.fw_major, self.fw_minor, self.caps, self.mac, self.data_port)

    @classmethod
    def decode(cls, b: bytes) -> "Hello":
        if len(b) != cls.SIZE:
            raise DecodeError("bad_payload", "hello size")
        role, ma, mi, caps, mac, port = struct.unpack("<BBBB6sH", b)
        return cls(role, ma, mi, caps, mac, port)


@dataclass
class Sample:
    sensor_id: int
    sflags: int
    value_milli: int

    @property
    def valid(self) -> bool:
        return bool(self.sflags & SFLAG_VALID)

    @property
    def simulated(self) -> bool:
        return bool(self.sflags & SFLAG_SIMULATED)

    @property
    def overridden(self) -> bool:
        return bool(self.sflags & SFLAG_OVERRIDDEN)

    @property
    def value(self) -> float:
        return self.value_milli / 1000.0


@dataclass
class Telemetry:
    FIXED_SIZE = 10
    node_state: int = 0
    rssi_dbm: int = 0
    free_heap_kb: int = 0
    ack_rtt_ms: int = 0xFFFF
    lost_total: int = 0
    samples: list[Sample] = field(default_factory=list)

    def encode(self) -> bytes:
        if len(self.samples) > MAX_SAMPLES:
            raise ValueError("too many samples")
        out = struct.pack(
            "<BbHHHBB",
            self.node_state,
            self.rssi_dbm,
            self.free_heap_kb,
            self.ack_rtt_ms,
            self.lost_total,
            len(self.samples),
            0,
        )
        for s in self.samples:
            out += struct.pack("<BBi", s.sensor_id, s.sflags, s.value_milli)
        return out

    @classmethod
    def decode(cls, b: bytes) -> "Telemetry":
        if len(b) < cls.FIXED_SIZE:
            raise DecodeError("bad_payload", "telemetry too short")
        st, rssi, heap, rtt, lost, n, _ = struct.unpack_from("<BbHHHBB", b)
        if n > MAX_SAMPLES or len(b) != cls.FIXED_SIZE + 6 * n:
            raise DecodeError("bad_payload", "sample count")
        samples = [Sample(*struct.unpack_from("<BBi", b, cls.FIXED_SIZE + 6 * i)) for i in range(n)]
        return cls(st, rssi, heap, rtt, lost, samples)


@dataclass
class Ack:
    SIZE = 8
    acked_seq: int = 0
    status: int = 0
    rx_window: int = 0

    def encode(self) -> bytes:
        return struct.pack("<IBBH", self.acked_seq, self.status, 0, self.rx_window)

    @classmethod
    def decode(cls, b: bytes) -> "Ack":
        if len(b) != cls.SIZE:
            raise DecodeError("bad_payload", "ack size")
        seq, status, _, win = struct.unpack("<IBBH", b)
        if status > AckStatus.REJECTED:
            raise DecodeError("bad_payload", "ack status")
        return cls(seq, status, win)


@dataclass
class Event:
    SIZE = 8
    code: int = 0
    arg0: int = 0
    arg1: int = 0
    arg2: int = 0

    def encode(self) -> bytes:
        return struct.pack("<BBBBI", self.code, self.arg0, self.arg1, 0, self.arg2)

    @classmethod
    def decode(cls, b: bytes) -> "Event":
        if len(b) != cls.SIZE:
            raise DecodeError("bad_payload", "event size")
        code, a0, a1, _, a2 = struct.unpack("<BBBBI", b)
        return cls(code, a0, a1, a2)


@dataclass
class Command:
    FIXED_SIZE = 4
    cmd_id: int = 0
    args: bytes = b""

    def encode(self) -> bytes:
        if len(self.args) > MAX_COMMAND_ARGS:
            raise ValueError("args too long")
        return struct.pack("<BBH", self.cmd_id, len(self.args), 0) + self.args

    @classmethod
    def decode(cls, b: bytes) -> "Command":
        if len(b) < cls.FIXED_SIZE:
            raise DecodeError("bad_payload", "command too short")
        cmd, n, _ = struct.unpack_from("<BBH", b)
        if n > MAX_COMMAND_ARGS or len(b) != cls.FIXED_SIZE + n:
            raise DecodeError("bad_payload", "command args")
        return cls(cmd, bytes(b[4:]))

    # Builders mirroring tb::make*()
    @classmethod
    def set_period(cls, period_ms: int) -> "Command":
        return cls(CommandId.SET_PERIOD, struct.pack("<I", period_ms))

    @classmethod
    def inject(cls, sensor_id: int, value_milli: int, hold_s: int = 0) -> "Command":
        return cls(CommandId.INJECT, struct.pack("<BiH", sensor_id, value_milli, hold_s))

    @classmethod
    def clear_inject(cls, sensor_id: int = 0xFF) -> "Command":
        return cls(CommandId.CLEAR_INJECT, bytes([sensor_id]))

    @classmethod
    def set_led(cls, mode: int) -> "Command":
        return cls(CommandId.SET_LED, bytes([mode]))

    @classmethod
    def set_profile(cls, profile: int) -> "Command":
        return cls(CommandId.SET_PROFILE, bytes([profile]))

    @classmethod
    def simple(cls, cmd_id: int) -> "Command":
        return cls(cmd_id, b"")


_PAYLOAD_TYPES = {
    MsgType.DISCOVER: Hello,
    MsgType.DISCOVER_REPLY: Hello,
    MsgType.TELEMETRY: Telemetry,
    MsgType.ACK: Ack,
    MsgType.EVENT: Event,
    MsgType.COMMAND: Command,
}


# --------------------------------------------------------------------------------------------
# Frames
# --------------------------------------------------------------------------------------------


@dataclass
class Frame:
    msg_type: int
    flags: int = 0
    node_id: int = 0
    seq: int = 0
    uptime_ms: int = 0
    payload: bytes = b""

    @property
    def ack_requested(self) -> bool:
        return bool(self.flags & FLAG_ACK_REQ)

    @property
    def retransmit(self) -> bool:
        return bool(self.flags & FLAG_RETRANSMIT)

    def body(self):
        """Decode the payload into its dataclass (Hello/Telemetry/Ack/Event/Command)."""
        return _PAYLOAD_TYPES[MsgType(self.msg_type)].decode(self.payload)


def encode_frame(frame: Frame) -> bytes:
    if len(frame.payload) > MAX_PAYLOAD:
        raise ValueError("payload too large")
    hdr = _HEADER.pack(
        MAGIC,
        VERSION,
        frame.msg_type,
        frame.flags,
        frame.node_id,
        len(frame.payload),
        frame.seq & 0xFFFFFFFF,
        frame.uptime_ms & 0xFFFFFFFF,
    )
    body = hdr + frame.payload
    return body + struct.pack("<H", crc16_ccitt(body))


def make_frame(msg_type: int, payload_obj, *, flags: int = 0, node_id: int = 0, seq: int = 0, uptime_ms: int = 0) -> bytes:
    return encode_frame(Frame(msg_type, flags, node_id, seq, uptime_ms, payload_obj.encode()))


def decode_frame(buf: bytes) -> Frame:
    """Validate in the same order as tb::decodeFrame(); raise DecodeError with the same code."""
    if len(buf) < MIN_FRAME:
        raise DecodeError("too_short")
    magic, version, mtype, flags, node, plen, seq, up = _HEADER.unpack_from(buf)
    if magic != MAGIC:
        raise DecodeError("bad_magic")
    if version != VERSION:
        raise DecodeError("bad_version")
    if plen > MAX_PAYLOAD or len(buf) != MIN_FRAME + plen:
        raise DecodeError("bad_length")
    (wire_crc,) = struct.unpack_from("<H", buf, HEADER_SIZE + plen)
    if crc16_ccitt(buf[: HEADER_SIZE + plen]) != wire_crc:
        raise DecodeError("bad_crc")
    try:
        mt = MsgType(mtype)
    except ValueError:
        raise DecodeError("unknown_type") from None
    payload = bytes(buf[HEADER_SIZE : HEADER_SIZE + plen])
    if not payload_size_valid(mt, payload):
        raise DecodeError("bad_payload")
    return Frame(mt, flags, node, seq, up, payload)


def payload_size_valid(mt: MsgType, payload: bytes) -> bool:
    """Rule 7, identical to tb::payloadSizeValid(): structural size check only."""
    n = len(payload)
    if mt in (MsgType.DISCOVER, MsgType.DISCOVER_REPLY):
        return n == Hello.SIZE
    if mt == MsgType.ACK:
        return n == Ack.SIZE
    if mt == MsgType.EVENT:
        return n == Event.SIZE
    if mt == MsgType.TELEMETRY:
        return n >= Telemetry.FIXED_SIZE and payload[8] <= MAX_SAMPLES and n == Telemetry.FIXED_SIZE + 6 * payload[8]
    if mt == MsgType.COMMAND:
        return n >= Command.FIXED_SIZE and payload[1] <= MAX_COMMAND_ARGS and n == Command.FIXED_SIZE + payload[1]
    return False


def seq_newer(a: int, b: int) -> bool:
    """RFC 1982-style: True if a is newer than b (32-bit wrap safe)."""
    d = (a - b) & 0xFFFFFFFF
    return 0 < d < 0x80000000
