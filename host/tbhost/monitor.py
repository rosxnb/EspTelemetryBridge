"""Live terminal monitor and data logger.

`Logger` writes every JSON line to a .jsonl file and flattens telemetry into a CSV (one row per
frame, one column per sensor) for spreadsheets/pandas. `Dashboard` redraws a compact status view
with ANSI escapes only (no curses), so it also works in a plain macOS Terminal or VS Code.
"""

from __future__ import annotations

import csv
import json
import sys
import threading
import time
from collections import deque
from pathlib import Path

from .link import Message

SENSORS = ["temp_chip", "adc_mv", "light_lux", "ir_prox"]
UNITS = {"temp_chip": "°C", "adc_mv": "mV", "light_lux": "lx", "ir_prox": ""}


class Logger:
    def __init__(self, out_dir: Path) -> None:
        out_dir.mkdir(parents=True, exist_ok=True)
        stamp = time.strftime("%Y%m%d-%H%M%S")
        self.jsonl_path = out_dir / f"session-{stamp}.jsonl"
        self.csv_path = out_dir / f"telemetry-{stamp}.csv"
        self._jsonl = self.jsonl_path.open("w")
        self._csv_f = self.csv_path.open("w", newline="")
        self._csv = csv.writer(self._csv_f)
        self._csv.writerow(["host_time", "node", "seq", "uptime_ms", "retx", "state", "rssi", "rtt_ms", "lost",
                            *SENSORS, *(f"{s}_valid" for s in SENSORS)])
        self._lock = threading.Lock()
        self.lines = 0

    def __call__(self, m: Message) -> None:
        with self._lock:
            self._jsonl.write(json.dumps(m, separators=(",", ":")) + "\n")
            self.lines += 1
            if m.get("type") == "telemetry":
                by = {s["name"]: s for s in m.get("samples", [])}
                self._csv.writerow([f"{m.get('_rx', time.time()):.3f}", m.get("node"), m.get("seq"), m.get("up"),
                                    int(bool(m.get("retx"))), m.get("state"), m.get("rssi"), m.get("rtt_ms"),
                                    m.get("lost"), *(by.get(s, {}).get("v", "") for s in SENSORS),
                                    *(int(bool(by.get(s, {}).get("valid"))) if s in by else "" for s in SENSORS)])
            if self.lines % 20 == 0:
                self._jsonl.flush()
                self._csv_f.flush()

    def close(self) -> None:
        with self._lock:
            self._jsonl.close()
            self._csv_f.close()


class Dashboard:
    def __init__(self) -> None:
        self.tel: Message | None = None
        self.stats: dict | None = None
        self.link = "?"
        self.boot: Message | None = None
        self.events: deque[str] = deque(maxlen=8)
        self.logs: deque[str] = deque(maxlen=4)
        self.tel_times: deque[float] = deque(maxlen=20)
        self._lock = threading.Lock()

    def __call__(self, m: Message) -> None:
        t = m.get("type")
        with self._lock:
            if t == "telemetry":
                self.tel = m
                self.tel_times.append(m.get("_rx", time.time()))
            elif t == "stats":
                self.stats = m
            elif t == "link":
                self.link = f"{m.get('event')} ({m.get('peer')})"
            elif t == "boot":
                self.boot = m
                self.events.appendleft(f"gateway boot: {m.get('reset_reason')}")
            elif t == "event":
                detail = {k: v for k, v in m.items() if k not in ("type", "t", "node", "seq", "up", "code", "_rx")}
                self.events.appendleft(f"{time.strftime('%H:%M:%S')} {m.get('code')} {detail}")
            elif t in ("rx_error", "wifi"):
                self.events.appendleft(f"{time.strftime('%H:%M:%S')} {t} {m.get('err') or m.get('event')}")
            elif t == "log":
                self.logs.appendleft(f"[{m.get('lvl')}] {m.get('msg')}")

    def render(self) -> str:
        with self._lock:
            out = ["\x1b[1mEspTelemetryBridge monitor\x1b[0m   (Ctrl-C to quit)", ""]
            tel = self.tel
            rate = 0.0
            if len(self.tel_times) >= 2:
                span = self.tel_times[-1] - self.tel_times[0]
                rate = (len(self.tel_times) - 1) / span if span > 0 else 0.0
            if tel:
                age = time.time() - tel.get("_rx", time.time())
                state = tel.get("state", "?")
                color = {"LINKED": 32, "DEGRADED": 33}.get(state, 31)
                rtt = tel.get("rtt_ms")
                out.append(f"Node {tel.get('node')}  state \x1b[{color}m{state:<9}\x1b[0m seq {tel.get('seq'):<7} "
                           f"rssi {tel.get('rssi')} dBm  rtt {rtt if rtt is not None else '-'} ms  lost {tel.get('lost')}  "
                           f"{rate:.2f} Hz  last {age:.1f}s ago")
                for s in tel.get("samples", []):
                    flags = "".join(f for f, on in (("SIM ", s.get("sim")), ("INJ ", s.get("inj"))) if on)
                    val = f"{s['v']:>10.3f} {UNITS.get(s['name'], ''):<3}" if s.get("valid") else "   INVALID     "
                    out.append(f"  {s['name']:<10} {val} {flags}")
            else:
                out.append("waiting for telemetry …")
            out += ["", f"Peer link: {self.link}"]
            st = self.stats
            if st:
                f = st.get("fault", {})
                errs = sum(st.get("err", {}).values())
                out.append(f"Gateway: rx {st['rx']}  ok {st['ok']}  dup {st['dup']}  stale {st['stale']}  "
                           f"decode-err {errs}  acks {st['acks_sent']}  heap {st.get('heap', 0) // 1024} KiB")
                fault = f.get("mode", "NONE")
                if fault != "NONE":
                    fault += f" {f.get('pct')}%" if fault != "BLACKOUT" else f" {f.get('blackout_left_ms')} ms left"
                out.append(f"Fault: {fault}  (dropped acks {f.get('dropped_acks')}, pkts {f.get('dropped_packets')}, "
                           f"corrupted {f.get('corrupted')}, blackout {f.get('blackout_drops')})")
            out += ["", "Events:"] + [f"  {e}" for e in self.events]
            out += ["", "Gateway log:"] + [f"  {line[:110]}" for line in self.logs]
            return "\n".join(out)

    def draw(self) -> None:
        sys.stdout.write("\x1b[H\x1b[2J" + self.render() + "\n")
        sys.stdout.flush()
