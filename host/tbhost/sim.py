"""Software stand-in for the two boards, served on a pseudo-terminal.

SimBench runs a simulated Node A (sensor node) and Node B (gateway) that exchange *real* TB protocol
frames (tbhost.protocol, byte-identical to the firmware) over a simulated lossy radio, while Node B
talks to the host over a pty using the same JSON-line/command interface as the firmware. The host
tools therefore exercise their real serial path, and the HIL scenarios can run in CI with no boards.

Behaviour mirrors the firmware's defaults: 1 s telemetry, ACK timeout 300 ms doubling per retry,
3 retries, DEGRADED after 3 lost frames, LINKED after 3 ACKs, rediscovery after 15 s degraded.
"""

from __future__ import annotations

import math
import os
import random
import select
import shlex
import threading
import time
import tty
from dataclasses import dataclass, field

from . import protocol as p

NODE_A_ID = 0x0A
NODE_B_ID = 0x0B
A_IP = "192.168.4.42"
B_IP = "192.168.4.10"
RESET_REASONS = {1: "power_on", 3: "software", 4: "panic", 6: "task_wdt"}
ERR_NAMES = ["too_short", "bad_magic", "bad_version", "bad_length", "bad_crc", "unknown_type", "bad_payload"]


SENSOR_ALIASES = {**p.SENSOR_BY_NAME, "temp": 1, "adc": 2, "light": 3, "lux": 3, "ir": 4}


def _sensor_id(s: str) -> int:
    """Same names/ids as tb::parseSensor()."""
    sid = SENSOR_ALIASES.get(s.lower())
    if sid is None:
        sid = int(s)
    if sid not in (1, 2, 3, 4):
        raise ValueError(s)
    return sid


def now_ms() -> int:
    return int(time.monotonic() * 1000)


@dataclass(order=True)
class _Packet:
    at: int
    to: str = field(compare=False)
    data: bytes = field(compare=False)


class SeqWindow:
    """Python twin of tb::SeqWindow (64-entry sliding window)."""

    def __init__(self) -> None:
        self.top: int | None = None
        self.seen: set[int] = set()
        self.in_order = 0

    def reset(self) -> None:
        self.__init__()

    def check(self, seq: int) -> str:
        if self.top is None:
            self.top, self.seen, self.in_order = seq, {seq}, 1
            return "new"
        if p.seq_newer(seq, self.top):
            self.in_order = self.in_order + 1 if (seq - self.top) & 0xFFFFFFFF == 1 else 1
            self.top = seq
            self.seen = {s for s in self.seen if (self.top - s) & 0xFFFFFFFF < 64} | {seq}
            return "new"
        if (self.top - seq) & 0xFFFFFFFF >= 64:
            return "stale"
        if seq in self.seen:
            return "duplicate"
        self.seen.add(seq)
        return "new"


# ================================================================================================
# Node A
# ================================================================================================


class SimNodeA:
    def __init__(self, bench: "SimBench", rng: random.Random) -> None:
        self.bench = bench
        self.rng = rng
        self.boot_count = 0
        self._boot(reason=1)

    def _boot(self, reason: int) -> None:
        t = now_ms()
        self.t0 = t
        self.boot_count += 1
        self.reset_reason = reason
        self.state = p.LinkState.DISCOVERING
        self.ready_at = t + 1500  # "Wi-Fi connect" delay after boot
        self.seq = 0
        self.inflight: dict[int, list] = {}  # seq -> [frame, deadline, retries, first_tx]
        self.lost_total = 0
        self.consec_lost = 0
        self.consec_ack = 0
        self.last_ack = t
        self.srtt: float | None = None
        self.period_ms = 1000
        self.next_tx = t
        self.next_discover = self.ready_at
        self.gateway_known = False
        self.events: list[p.Event] = [p.Event(p.EventCode.BOOT, reason, 0, self.boot_count)]
        self.cmd_window = SeqWindow()
        self.inject: dict[int, tuple[int, int]] = {}  # id -> (value_milli, until_ms or 0)
        self.profile = 0
        self.led = 0
        self.reboot_at: int | None = None
        self.consec_invalid = {3: 0, 4: 0}
        self.faulted = {3: False, 4: False}
        self.last_sample = 0
        self.stuck: dict[int, int] = {}
        self.ir_until = 0

    def uptime(self) -> int:
        return now_ms() - self.t0

    # ---------------------------------------------------------------- frames out
    def _frame(self, mtype, payload_obj, ack_req: bool) -> bytes:
        f = p.make_frame(mtype, payload_obj, flags=p.FLAG_ACK_REQ if ack_req else 0, node_id=NODE_A_ID,
                         seq=self.seq, uptime_ms=self.uptime())
        self.seq = (self.seq + 1) & 0xFFFFFFFF
        return f

    def _send_reliable(self, mtype, payload_obj) -> None:
        seq = self.seq
        f = self._frame(mtype, payload_obj, True)
        t = now_ms()
        self.inflight[seq] = [f, t + self._rto(0), 0, t]
        self.bench.air_send("B", f)

    def _rto(self, retries: int) -> int:
        base = max(300, int(2 * self.srtt)) if self.srtt else 300
        return min(base * (2**retries), 3000)

    def _transition(self, to: p.LinkState) -> None:
        if to == self.state:
            return
        self.events.append(p.Event(p.EventCode.STATE_CHANGE, int(self.state), int(to), 0))
        self.state = to
        self.consec_ack = self.consec_lost = 0
        if to == p.LinkState.DEGRADED:
            self.last_ack = now_ms()
        if to == p.LinkState.DISCOVERING:
            self.inflight.clear()
            self.gateway_known = False
            self.next_discover = now_ms()

    # ---------------------------------------------------------------- sensors
    def _read(self, sid: int, t: int) -> tuple[bool, int]:
        if sid == 1:
            return True, int(31000 + 300 * math.sin(t / 20000) + self.rng.randint(-50, 50))
        if sid == 2:
            return True, 1650000 + self.rng.randint(-3000, 3000)
        if self.profile == 3 and self.rng.random() < 0.8:
            return False, 0
        if self.profile == 2 and sid in self.stuck:
            return True, self.stuck[sid]
        if sid == 3:
            day = max(0.0, math.sin(2 * math.pi * (t % 120000) / 120000))
            v = 5000 + int(day * 795000)
            noise = 25 if self.profile == 1 else 2
            v = max(0, v + self.rng.randint(-v * noise // 100, v * noise // 100))
        else:
            if self.profile == 1:
                v = 1000 if self.rng.random() < 0.5 else 0
            else:
                if t >= self.ir_until and self.rng.random() < 0.015:
                    self.ir_until = t + self.rng.randint(2000, 6000)
                v = 1000 if t < self.ir_until else 0
        self.stuck[sid] = v
        return True, v

    def _sample_health(self, t: int) -> None:
        if t - self.last_sample < 250:
            return
        self.last_sample = t
        for sid in (3, 4):
            valid, _ = self._read(sid, t)
            self.consec_invalid[sid] = 0 if valid else self.consec_invalid[sid] + 1
            if not valid and self.consec_invalid[sid] == 5 and not self.faulted[sid]:
                self.faulted[sid] = True
                self.events.append(p.Event(p.EventCode.SENSOR_FAULT, 1, sid, 0))
            elif valid and self.faulted[sid]:
                self.faulted[sid] = False
                self.events.append(p.Event(p.EventCode.SENSOR_FAULT, 0, sid, 0))

    def _samples(self, t: int) -> list[p.Sample]:
        out = []
        for sid in (1, 2, 3, 4):
            flags = p.SFLAG_SIMULATED if sid >= 3 else 0
            if sid in self.inject:
                v, until = self.inject[sid]
                if until and t >= until:
                    del self.inject[sid]
                else:
                    out.append(p.Sample(sid, flags | p.SFLAG_VALID | p.SFLAG_OVERRIDDEN, v))
                    continue
            valid, v = self._read(sid, t)
            out.append(p.Sample(sid, flags | (p.SFLAG_VALID if valid else 0), v))
        return out

    # ---------------------------------------------------------------- frames in
    def on_frame(self, data: bytes) -> None:
        try:
            f = p.decode_frame(data)
        except p.DecodeError:
            return
        t = now_ms()
        if f.msg_type == p.MsgType.DISCOVER_REPLY and self.state == p.LinkState.DISCOVERING:
            self.gateway_known = True
            self._transition(p.LinkState.LINKED)
            self.next_tx = t
        elif f.msg_type == p.MsgType.ACK and self.gateway_known:
            ack = f.body()
            slot = self.inflight.pop(ack.acked_seq, None)
            if slot is None:
                return
            if slot[2] == 0:
                rtt = t - slot[3]
                self.srtt = rtt if self.srtt is None else self.srtt + (rtt - self.srtt) / 8
            self.last_ack = t
            if self.state == p.LinkState.LINKED:
                self.consec_lost = 0
            elif self.state == p.LinkState.DEGRADED:
                self.consec_ack += 1
                if self.consec_ack >= 3:
                    self._transition(p.LinkState.LINKED)
        elif f.msg_type == p.MsgType.COMMAND and self.gateway_known:
            if self.cmd_window.check(f.seq) != "new":
                status = p.AckStatus.DUPLICATE
            else:
                status = self._execute(f.body(), t)
            self.bench.air_send("B", self._frame(p.MsgType.ACK, p.Ack(f.seq, status, 0), False))

    def _execute(self, c: p.Command, t: int) -> int:
        import struct

        try:
            if c.cmd_id == p.CommandId.SET_PERIOD:
                (ms,) = struct.unpack("<I", c.args)
                if not 200 <= ms <= 60000:
                    return p.AckStatus.REJECTED
                self.period_ms, self.next_tx = ms, t + ms
            elif c.cmd_id == p.CommandId.INJECT:
                sid, v, hold = struct.unpack("<BiH", c.args)
                if sid not in (1, 2, 3, 4):
                    return p.AckStatus.REJECTED
                self.inject[sid] = (v, t + hold * 1000 if hold else 0)
            elif c.cmd_id == p.CommandId.CLEAR_INJECT:
                sid = c.args[0]
                self.inject = {} if sid == 0xFF else {k: v for k, v in self.inject.items() if k != sid}
            elif c.cmd_id == p.CommandId.SET_LED:
                if c.args[0] > 4:
                    return p.AckStatus.REJECTED
                self.led = c.args[0]
            elif c.cmd_id == p.CommandId.SET_PROFILE:
                if c.args[0] > 3:
                    return p.AckStatus.REJECTED
                self.profile = c.args[0]
            elif c.cmd_id == p.CommandId.REBOOT:
                self.reboot_at = t + 500
            elif c.cmd_id == p.CommandId.FORGET_WIFI:
                self.reboot_at = t + 500  # simulated as a restart; real node enters provisioning
            else:
                return p.AckStatus.REJECTED
        except (struct.error, IndexError):
            return p.AckStatus.REJECTED
        return p.AckStatus.OK

    # ---------------------------------------------------------------- clock
    def tick(self) -> None:
        t = now_ms()
        if self.reboot_at is not None and t >= self.reboot_at:
            self._boot(reason=3)
            return
        if t < self.ready_at:
            return
        self._sample_health(t)

        if self.state == p.LinkState.DISCOVERING:
            if t >= self.next_discover:
                hello = p.Hello(1, 1, 0, 0x01, bytes.fromhex("40ca63aabb42"), 47801)
                self.bench.air_send("B", self._frame(p.MsgType.DISCOVER, hello, False))
                self.next_discover = t + 1000
            return

        for seq, slot in list(self.inflight.items()):
            if t < slot[1]:
                continue
            if slot[2] >= 3:
                del self.inflight[seq]
                self.lost_total += 1
                if self.state == p.LinkState.LINKED:
                    self.consec_lost += 1
                    if self.consec_lost >= 3:
                        self._transition(p.LinkState.DEGRADED)
                elif self.state == p.LinkState.DEGRADED:
                    self.consec_ack = 0
                continue
            slot[2] += 1
            if slot[2] == 1:
                f = p.decode_frame(slot[0])
                f.flags |= p.FLAG_RETRANSMIT
                slot[0] = p.encode_frame(f)
            slot[1] = t + self._rto(slot[2])
            self.bench.air_send("B", slot[0])

        if self.state == p.LinkState.DEGRADED and t - self.last_ack >= 15000:
            self._transition(p.LinkState.DISCOVERING)
            return

        while self.events and len(self.inflight) < 4:
            self._send_reliable(p.MsgType.EVENT, self.events.pop(0))
        if t >= self.next_tx:
            self.next_tx += self.period_ms
            if self.next_tx < t:
                self.next_tx = t + self.period_ms
            if len(self.inflight) < 4:
                tel = p.Telemetry(int(self.state), -55 + self.rng.randint(-3, 3), 180,
                                  int(self.srtt) if self.srtt is not None else 0xFFFF,
                                  min(self.lost_total, 0xFFFF), self._samples(t))
                self._send_reliable(p.MsgType.TELEMETRY, tel)


# ================================================================================================
# Node B
# ================================================================================================


class SimGateway:
    def __init__(self, bench: "SimBench", rng: random.Random) -> None:
        self.bench = bench
        self.rng = rng
        self.t0 = now_ms()
        self.seq = 0
        self.fault = "NONE"
        self.pct = 0
        self.blackout_until = 0
        self.peer_known = False
        self.peer_up = False
        self.last_rx = 0
        self.frames = 0
        self.window = SeqWindow()
        self.pending: dict[int, list] = {}  # seq -> [frame, deadline, retries, host_id, name]
        self.reset_stats()
        self.next_stats = now_ms() + 5000

    def reset_stats(self) -> None:
        self.st = {k: 0 for k in ("rx", "ok", "dup", "stale", "foreign", "acks_sent", "telemetry", "events",
                                  "discover_replies", "host_cmds", "host_errors")}
        self.err = {k: 0 for k in ERR_NAMES}
        self.fst = {"dropped_acks": 0, "dropped_packets": 0, "corrupted": 0, "blackout_drops": 0}
        self.cmd = {"sent": 0, "acked": 0, "rejected": 0, "timeout": 0, "retx": 0}

    def t(self) -> int:
        return now_ms() - self.t0

    def emit(self, **msg) -> None:
        self.bench.serial_out(msg)

    def boot(self) -> None:
        self.emit(type="boot", fw="1.0", role="gateway", reset_reason="power_on", abnormal=False, boot_count=1)
        self.emit(type="wifi", t=self.t(), event="got_ip", up=True, ip=B_IP, reason=0, ssid="SimNet")

    # ---------------------------------------------------------------- faults
    def _expire(self) -> None:
        if self.fault == "BLACKOUT" and now_ms() >= self.blackout_until:
            self.fault = "NONE"

    def _chance(self) -> bool:
        return self.rng.randrange(100) < self.pct

    def _allow_tx(self) -> bool:
        self._expire()
        if self.fault == "BLACKOUT":
            self.fst["blackout_drops"] += 1
            return False
        return True

    def _send(self, mtype, payload_obj, reliable=False, host_id=-1, name="") -> None:
        f = p.make_frame(mtype, payload_obj, flags=p.FLAG_ACK_REQ if reliable else 0, node_id=NODE_B_ID,
                         seq=self.seq, uptime_ms=self.t())
        if reliable:
            self.pending[self.seq] = [f, now_ms() + 300, 0, host_id, name]
        self.seq += 1
        if self._allow_tx():
            self.bench.air_send("A", f)

    # ---------------------------------------------------------------- radio in
    def on_datagram(self, data: bytes) -> None:
        self.st["rx"] += 1
        self._expire()
        buf = bytearray(data)
        if self.fault == "BLACKOUT":
            self.fst["blackout_drops"] += 1
            return
        if self.fault == "DROP_PKT" and self._chance():
            self.fst["dropped_packets"] += 1
            return
        if self.fault == "CORRUPT" and self._chance():
            bit = self.rng.randrange(len(buf) * 8)
            buf[bit // 8] ^= 1 << (bit % 8)
            self.fst["corrupted"] += 1
        try:
            f = p.decode_frame(bytes(buf))
        except p.DecodeError as e:
            self.err[e.code] += 1
            self.emit(type="rx_error", t=self.t(), err=e.code, **{"from": A_IP}, len=len(buf))
            return
        t = now_ms()
        if f.msg_type == p.MsgType.DISCOVER:
            if not self.peer_known:
                self.peer_known = True
            self.last_rx = t
            self._send(p.MsgType.DISCOVER_REPLY, p.Hello(2, 1, 0, 0x04, bytes.fromhex("24dcc3112233"), 47800))
            self.st["discover_replies"] += 1
            self.emit(type="link", t=self.t(), event="discover", up=self.peer_up, peer=A_IP, port=47801, node=NODE_A_ID)
            return
        if not self.peer_known:
            self.st["foreign"] += 1
            return
        self.last_rx = t
        self.frames += 1
        if not self.peer_up:
            self.peer_up = True
            self.emit(type="link", t=self.t(), event="up", up=True, peer=A_IP, port=47801, node=NODE_A_ID)
        if f.msg_type in (p.MsgType.TELEMETRY, p.MsgType.EVENT):
            body = f.body()
            if f.msg_type == p.MsgType.EVENT and body.code == p.EventCode.BOOT and not f.retransmit:
                self.window.reset()
            verdict = self.window.check(f.seq)
            if verdict == "new":
                self.st["ok"] += 1
                self._forward(f, body)
            else:
                self.st["dup" if verdict == "duplicate" else "stale"] += 1
            if f.ack_requested:
                self._expire()
                if self.fault == "DROP_ACK" and self._chance():
                    self.fst["dropped_acks"] += 1
                else:
                    status = p.AckStatus.OK if verdict == "new" else p.AckStatus.DUPLICATE
                    self._send(p.MsgType.ACK, p.Ack(f.seq, status, self.window.in_order))
                    self.st["acks_sent"] += 1
        elif f.msg_type == p.MsgType.ACK:
            ack = f.body()
            slot = self.pending.pop(ack.acked_seq, None)
            if slot is None:
                return
            ok = ack.status != p.AckStatus.REJECTED
            self.cmd["acked" if ok else "rejected"] += 1
            resp = dict(type="resp", id=slot[3], cmd=slot[4], ok=ok, node_status=p.AckStatus(ack.status).name)
            if not ok:
                resp["err"] = "rejected by sensor node"
            self.emit(**resp)

    def _forward(self, f: p.Frame, body) -> None:
        if f.msg_type == p.MsgType.TELEMETRY:
            self.st["telemetry"] += 1
            self.emit(type="telemetry", t=self.t(), node=f.node_id, seq=f.seq, up=f.uptime_ms, retx=f.retransmit,
                      state=p.LinkState(body.node_state).name, rssi=body.rssi_dbm, heap_kb=body.free_heap_kb,
                      rtt_ms=None if body.ack_rtt_ms == 0xFFFF else body.ack_rtt_ms, lost=body.lost_total,
                      samples=[dict(id=s.sensor_id, name=p.SENSOR_NAMES.get(s.sensor_id, "unknown"),
                                    v=round(s.value_milli / 1000, 3), valid=s.valid, sim=s.simulated, inj=s.overridden)
                               for s in body.samples])
            return
        self.st["events"] += 1
        ev = dict(type="event", t=self.t(), node=f.node_id, seq=f.seq, up=f.uptime_ms,
                  code=p.EventCode(body.code).name)
        if body.code == p.EventCode.BOOT:
            ev.update(reset_reason=RESET_REASONS.get(body.arg0, "unknown"), abnormal=bool(body.arg1),
                      boot_count=body.arg2)
        elif body.code == p.EventCode.STATE_CHANGE:
            ev.update(**{"from": p.LinkState(body.arg0).name, "to": p.LinkState(body.arg1).name, "cause": body.arg2})
        elif body.code == p.EventCode.SENSOR_FAULT:
            ev.update(sensor=p.SENSOR_NAMES.get(body.arg1, "unknown"), faulted=bool(body.arg0))
        elif body.code == p.EventCode.WIFI_LOST:
            ev.update(outage_ms=body.arg2)
        self.emit(**ev)

    # ---------------------------------------------------------------- host side
    def stats_obj(self) -> dict:
        t = now_ms()
        return dict(t=self.t(), **{k: self.st[k] for k in ("rx", "ok", "dup", "stale")}, err=dict(self.err),
                    foreign=self.st["foreign"], acks_sent=self.st["acks_sent"], telemetry=self.st["telemetry"],
                    events=self.st["events"], discover_replies=self.st["discover_replies"],
                    fault=dict(mode=self.fault, pct=self.pct,
                               blackout_left_ms=max(0, self.blackout_until - t) if self.fault == "BLACKOUT" else 0,
                               **self.fst),
                    cmd=dict(self.cmd), peer=dict(up=self.peer_up, ip=A_IP if self.peer_known else "",
                                                  frames=self.frames, silent_ms=t - self.last_rx if self.peer_known else 0,
                                                  reboots=0, in_order=self.window.in_order),
                    serial=dict(dropped=0, rx_overflows=0, host_cmds=self.st["host_cmds"],
                                host_errors=self.st["host_errors"]),
                    heap=180000, heap_min=170000, stack_free=3100)

    def handle_line(self, line: str) -> None:
        rid, name = -1, "?"
        if len(line) > 200:
            return self._err(-1, "?", "line too long")
        head, _, rest = line.strip().partition(" ")
        if head.startswith("#"):  # like the firmware: take the id first so errors reach the requester
            if not head[1:].isdigit():
                return self._err(-1, "?", "bad #id")
            rid, line = int(head[1:]), rest
        try:
            toks = shlex.split(line)
        except ValueError:
            return self._err(rid, "?", "unterminated quote")
        if len(toks) > 6 - (rid >= 0):
            return self._err(rid, "?", "too many arguments")
        if not toks:
            return self._err(rid, "?", "empty")
        verb = toks[0].upper()
        args = toks[1:]
        ok = lambda n: self.emit(type="resp", id=rid, cmd=n, ok=True)  # noqa: E731
        try:
            if verb == "PING" and not args:
                ok("PING")
            elif verb == "STATUS" and not args:
                self.emit(type="resp", id=rid, cmd="STATUS", ok=True,
                          data=dict(fw="1.0", uptime_ms=self.t(), ssid="SimNet", wifi_up=True, ip=B_IP, rssi=-48,
                                    port=47800, peer_up=self.peer_up, peer_ip=A_IP if self.peer_known else "",
                                    peer_node=NODE_A_ID if self.peer_known else 0, fault=self.fault, fault_pct=self.pct))
            elif verb == "STATS" and not args:
                self.emit(type="resp", id=rid, cmd="STATS", ok=True, data=self.stats_obj())
            elif verb == "STATS" and [a.upper() for a in args] == ["RESET"]:
                self.reset_stats()
                ok("STATS RESET")
            elif verb == "HELP":
                self.emit(type="resp", id=rid, cmd="HELP", ok=True, err="PING|STATUS|STATS [RESET]|WIFI|FAULT|SEED|INJECT|CMD|REBOOT")
            elif verb == "SEED" and len(args) == 1:
                self.rng.seed(int(args[0]))
                ok("SEED")
            elif verb == "WIFI" and 1 <= len(args) <= 2:
                ok("WIFI")
            elif verb == "REBOOT" and not args:
                ok("REBOOT")
            elif verb == "FAULT" and args:
                mode = args[0].upper()
                if mode == "NONE" and len(args) == 1:
                    self.fault, self.pct = "NONE", 0
                elif mode == "BLACKOUT" and len(args) == 2 and 1 <= int(args[1]) <= 600000:
                    self.fault, self.pct, self.blackout_until = "BLACKOUT", 0, now_ms() + int(args[1])
                elif mode in ("DROP_ACK", "DROP_PKT", "CORRUPT") and len(args) == 2 and 0 <= int(args[1]) <= 100:
                    self.fault, self.pct = mode, int(args[1])
                else:
                    return self._err(rid, "?", "usage: FAULT NONE|DROP_ACK p|DROP_PKT p|CORRUPT p|BLACKOUT ms")
                ok("FAULT")
            elif verb == "INJECT" and len(args) in (2, 3):
                sid = _sensor_id(args[0])
                milli = round(float(args[1]) * 1000)
                hold = int(args[2]) if len(args) == 3 else 0
                self._node_cmd(rid, "INJECT", p.Command.inject(sid, milli, hold))
            elif verb == "CMD" and args:
                sub = args[0].upper()
                leds = ["AUTO", "OFF", "ON", "BLINK", "BREATHE"]
                profiles = ["NORMAL", "NOISY", "STUCK", "FAILING"]
                if sub == "PERIOD" and len(args) == 2 and 200 <= int(args[1]) <= 60000:
                    self._node_cmd(rid, "CMD PERIOD", p.Command.set_period(int(args[1])))
                elif sub == "CLEAR" and len(args) <= 2:
                    sid = 0xFF if len(args) == 1 else _sensor_id(args[1])
                    self._node_cmd(rid, "CMD CLEAR", p.Command.clear_inject(sid))
                elif sub == "LED" and len(args) == 2:
                    m = leds.index(args[1].upper()) if args[1].upper() in leds else int(args[1])
                    if not 0 <= m <= 4:
                        raise ValueError
                    self._node_cmd(rid, "CMD LED", p.Command.set_led(m))
                elif sub == "PROFILE" and len(args) == 2:
                    m = profiles.index(args[1].upper()) if args[1].upper() in profiles else int(args[1])
                    if not 0 <= m <= 3:
                        raise ValueError
                    self._node_cmd(rid, "CMD PROFILE", p.Command.set_profile(m))
                elif sub == "REBOOT" and len(args) == 1:
                    self._node_cmd(rid, "CMD REBOOT", p.Command.simple(p.CommandId.REBOOT))
                elif sub == "FORGET_WIFI" and len(args) == 1:
                    self._node_cmd(rid, "CMD FORGET_WIFI", p.Command.simple(p.CommandId.FORGET_WIFI))
                else:
                    return self._err(rid, "?", "unknown CMD")
            else:
                return self._err(rid, name, "unknown command (try HELP)")
            self.st["host_cmds"] += 1
        except (ValueError, IndexError):
            self._err(rid, "?", "bad argument")

    def _err(self, rid: int, name: str, msg: str) -> None:
        self.st["host_errors"] += 1
        self.emit(type="resp", id=rid, cmd=name, ok=False, err=msg)

    def _node_cmd(self, rid: int, name: str, cmd: p.Command) -> None:
        if not self.peer_known:
            return self._err(rid, name, "sensor node not discovered")
        if len(self.pending) >= 4:
            return self._err(rid, name, "command window full")
        self.cmd["sent"] += 1
        self._send(p.MsgType.COMMAND, cmd, reliable=True, host_id=rid, name=name)

    def tick(self) -> None:
        t = now_ms()
        for seq, slot in list(self.pending.items()):
            if t < slot[1]:
                continue
            if slot[2] >= 3:
                del self.pending[seq]
                self.cmd["timeout"] += 1
                self.emit(type="resp", id=slot[3], cmd=slot[4], ok=False, err="no ACK from sensor node")
                continue
            slot[2] += 1
            self.cmd["retx"] += 1
            slot[1] = t + 300 * (2 ** slot[2])
            if self._allow_tx():
                self.bench.air_send("A", slot[0])
        if self.peer_up and t - self.last_rx > 10000:
            self.peer_up = False
            self.emit(type="link", t=self.t(), event="timeout", up=False, peer=A_IP, port=47801, node=NODE_A_ID)
        if t >= self.next_stats:
            self.next_stats = t + 5000
            self.emit(type="stats", **self.stats_obj())


# ================================================================================================
# Bench
# ================================================================================================


class SimBench:
    """Owns the pty, the simulated radio and both nodes. `port` is the path to open with pyserial."""

    def __init__(self, seed: int = 1, latency_ms: int = 8) -> None:
        import json

        self._json = json
        self.rng = random.Random(seed)
        self.latency_ms = latency_ms
        self.master, slave = os.openpty()
        tty.setraw(slave)  # no echo, no CR/LF translation: behaves like a USB-UART
        self.port = os.ttyname(slave)
        self._slave = slave
        self._air: list[_Packet] = []
        self._out: list[bytes] = []
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self.gateway = SimGateway(self, random.Random(seed + 1))
        self.node_a = SimNodeA(self, random.Random(seed + 2))
        self._thread = threading.Thread(target=self._run, name="tb-sim", daemon=True)

    def start(self) -> "SimBench":
        self.gateway.boot()
        self._thread.start()
        return self

    def stop(self) -> None:
        self._stop.set()
        self._thread.join(timeout=1)
        os.close(self.master)
        os.close(self._slave)

    def __enter__(self) -> "SimBench":
        return self.start()

    def __exit__(self, *exc) -> None:
        self.stop()

    # called by the nodes ---------------------------------------------------------------------
    def air_send(self, to: str, data: bytes) -> None:
        jitter = self.rng.randint(0, 4)
        self._air.append(_Packet(now_ms() + self.latency_ms + jitter, to, data))

    def serial_out(self, msg: dict) -> None:
        self._out.append((self._json.dumps(msg, separators=(",", ":")) + "\n").encode())

    # main loop -------------------------------------------------------------------------------
    def _run(self) -> None:
        rx = b""
        while not self._stop.is_set():
            r, _, _ = select.select([self.master], [], [], 0.005)
            if r:
                try:
                    rx += os.read(self.master, 4096)
                except OSError:
                    return
                while b"\n" in rx:
                    line, rx = rx.split(b"\n", 1)
                    text = line.decode(errors="replace").strip()
                    if text:
                        self.gateway.handle_line(text)
            t = now_ms()
            self._air.sort()
            while self._air and self._air[0].at <= t:
                pkt = self._air.pop(0)
                (self.gateway.on_datagram if pkt.to == "B" else self.node_a.on_frame)(pkt.data)
            self.node_a.tick()
            self.gateway.tick()
            while self._out:
                data = self._out.pop(0)
                try:
                    os.write(self.master, data)
                except OSError:
                    return
