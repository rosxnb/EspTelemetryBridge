"""Python protocol mirror vs. the C++ golden vectors and the decoder rules."""

import random
from pathlib import Path

import pytest

from tbhost import protocol as p

VECTORS = Path(__file__).resolve().parents[2] / "components" / "tb_protocol" / "test" / "vectors.txt"


def load_vectors() -> dict[str, bytes]:
    out = {}
    for line in VECTORS.read_text().splitlines():
        if line and not line.startswith("#"):
            name, hexstr = line.split()
            out[name] = bytes.fromhex(hexstr)
    return out


V = load_vectors()


def test_crc_check_value():
    assert p.crc16_ccitt(b"123456789") == 0x29B1
    assert p.crc16_ccitt(b"") == 0xFFFF


def test_vectors_present():
    assert set(V) == {
        "discover", "discover_reply", "telemetry_4", "telemetry_retx_empty",
        "ack_dup", "event_boot", "command_inject", "command_reboot",
    }


# The Python encoder must produce byte-identical frames to the C++ encoder (vectors_def.hpp).
ENCODE_CASES = {
    "discover": lambda: p.make_frame(
        p.MsgType.DISCOVER, p.Hello(1, 1, 0, 0x03, bytes.fromhex("24587caabbcc"), 47801), node_id=0x0A, seq=1, uptime_ms=1234),
    "discover_reply": lambda: p.make_frame(
        p.MsgType.DISCOVER_REPLY, p.Hello(2, 1, 0, 0x04, bytes.fromhex("30aea4010203"), 47800), node_id=0x0B, seq=7, uptime_ms=99000),
    "telemetry_4": lambda: p.make_frame(
        p.MsgType.TELEMETRY,
        p.Telemetry(p.LinkState.LINKED, -61, 187, 14, 2, [
            p.Sample(1, p.SFLAG_VALID, 31250),
            p.Sample(2, p.SFLAG_VALID, 1650000),
            p.Sample(3, p.SFLAG_VALID | p.SFLAG_SIMULATED, 420500),
            p.Sample(4, p.SFLAG_SIMULATED, -1),
        ]),
        flags=p.FLAG_ACK_REQ, node_id=0x0A, seq=42, uptime_ms=600123),
    "telemetry_retx_empty": lambda: p.make_frame(
        p.MsgType.TELEMETRY, p.Telemetry(node_state=p.LinkState.DEGRADED, ack_rtt_ms=0xFFFF),
        flags=p.FLAG_ACK_REQ | p.FLAG_RETRANSMIT, node_id=0x0A, seq=0xFFFFFFFF, uptime_ms=0xFFFFFFFE),
    "ack_dup": lambda: p.make_frame(p.MsgType.ACK, p.Ack(42, p.AckStatus.DUPLICATE, 17), node_id=0x0B, seq=8, uptime_ms=99100),
    "event_boot": lambda: p.make_frame(
        p.MsgType.EVENT, p.Event(p.EventCode.BOOT, 3, 0, 12), flags=p.FLAG_ACK_REQ, node_id=0x0A, seq=0, uptime_ms=310),
    "command_inject": lambda: p.make_frame(
        p.MsgType.COMMAND, p.Command.inject(3, -12345, 30), flags=p.FLAG_ACK_REQ, node_id=0x0B, seq=9, uptime_ms=99200),
    "command_reboot": lambda: p.make_frame(
        p.MsgType.COMMAND, p.Command.simple(p.CommandId.REBOOT), flags=p.FLAG_ACK_REQ, node_id=0x0B, seq=10, uptime_ms=99300),
}


@pytest.mark.parametrize("name", sorted(ENCODE_CASES))
def test_encode_matches_cpp(name):
    assert ENCODE_CASES[name]().hex() == V[name].hex()


@pytest.mark.parametrize("name", sorted(V))
def test_decode_roundtrip(name):
    f = p.decode_frame(V[name])
    f.body()  # payload parses
    assert p.encode_frame(f) == V[name]


def test_telemetry_fields():
    t = p.decode_frame(V["telemetry_4"]).body()
    assert t.node_state == p.LinkState.LINKED
    assert t.rssi_dbm == -61
    assert [s.sensor_id for s in t.samples] == [1, 2, 3, 4]
    assert t.samples[0].value == pytest.approx(31.25)
    assert t.samples[3].simulated and not t.samples[3].valid


def _fix_crc(b: bytearray) -> bytes:
    b[-2:] = p.crc16_ccitt(bytes(b[:-2])).to_bytes(2, "little")
    return bytes(b)


@pytest.mark.parametrize(
    "mutate,code",
    [
        (lambda b: b[:5], "too_short"),
        (lambda b: bytes([b[0] ^ 0xFF]) + b[1:], "bad_magic"),
        (lambda b: b[:2] + b"\x02" + b[3:], "bad_version"),
        (lambda b: b[:-1], "bad_length"),
        (lambda b: b[:6] + b"\xff\xff" + b[8:], "bad_length"),
        (lambda b: b[:20] + bytes([b[20] ^ 1]) + b[21:], "bad_crc"),
        (lambda b: _fix_crc(bytearray(b[:3] + b"\x7e" + b[4:])), "unknown_type"),
        (lambda b: _fix_crc(bytearray(b[:3] + b"\x11" + b[4:])), "bad_payload"),
    ],
)
def test_decode_errors(mutate, code):
    with pytest.raises(p.DecodeError) as e:
        p.decode_frame(mutate(V["telemetry_4"]))
    assert e.value.code == code


def test_fuzz_never_raises_unexpected():
    rng = random.Random(1234)
    for _ in range(20000):
        n = rng.randrange(0, 260)
        b = bytearray(rng.getrandbits(8) for _ in range(n))
        if n >= 3 and rng.random() < 0.5:
            b[0:3] = b"\x42\x54\x01"
        try:
            p.decode_frame(bytes(b))
        except p.DecodeError:
            pass


def test_seq_newer_wraps():
    assert p.seq_newer(0, 0xFFFFFFFF)
    assert not p.seq_newer(0xFFFFFFFF, 0)
    assert not p.seq_newer(5, 5)
