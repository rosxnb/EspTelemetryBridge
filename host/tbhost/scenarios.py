"""Automated HIL scenarios. Each scenario drives the bench through Node B's serial interface and
checks observable behaviour only (JSON lines), so the same code runs against real boards or the
simulator. A scenario returns a list of Check results; the runner turns them into JSON/Markdown.
"""

from __future__ import annotations

import json
import platform
import time
from collections.abc import Callable
from dataclasses import asdict, dataclass, field
from pathlib import Path

from .link import GatewayLink, Message, Recorder


@dataclass
class Check:
    name: str
    ok: bool
    detail: str = ""


@dataclass
class ScenarioResult:
    name: str
    description: str
    passed: bool
    duration_s: float
    checks: list[Check] = field(default_factory=list)
    metrics: dict = field(default_factory=dict)
    error: str = ""


class Ctx:
    """What a scenario gets: the link, a recorder, and helpers that record checks."""

    def __init__(self, link: GatewayLink, rec: Recorder, speed: float) -> None:
        self.link = link
        self.rec = rec
        self.speed = speed  # timeouts are multiplied by this (slow Wi-Fi, long boots)
        self.checks: list[Check] = []
        self.metrics: dict = {}

    def check(self, name: str, ok: bool, detail: str = "") -> bool:
        self.checks.append(Check(name, bool(ok), detail))
        return bool(ok)

    def cmd(self, command: str, expect_ok: bool = True, timeout: float = 5.0) -> Message | None:
        try:
            r = self.link.request(command, timeout * self.speed)
        except TimeoutError as e:
            self.check(f"`{command}` answered", False, str(e))
            return None
        self.check(f"`{command}` -> ok={expect_ok}", r.get("ok") == expect_ok, r.get("err", ""))
        return r

    def wait(self, pred: Callable[[Message], bool], timeout: float, mark: int | None = None) -> Message | None:
        return self.rec.wait_for(pred, timeout * self.speed, mark)

    def stats(self) -> dict:
        r = self.link.request("STATS", 5 * self.speed)
        return r.get("data", {})

    def sleep(self, s: float) -> None:
        time.sleep(s * self.speed)


def is_telemetry(m: Message) -> bool:
    return m.get("type") == "telemetry"


def state_event(to: str) -> Callable[[Message], bool]:
    return lambda m: m.get("type") == "event" and m.get("code") == "STATE_CHANGE" and m.get("to") == to


# ------------------------------------------------------------------------------------------------
# Scenarios
# ------------------------------------------------------------------------------------------------

SCENARIOS: dict[str, tuple[str, Callable[[Ctx], None]]] = {}


def scenario(name: str, description: str):
    def deco(fn: Callable[[Ctx], None]):
        SCENARIOS[name] = (description, fn)
        return fn

    return deco


@scenario("link_up", "Gateway answers, sensor node is discovered and streams LINKED telemetry")
def s_link_up(c: Ctx) -> None:
    c.cmd("FAULT NONE")
    c.cmd("CMD PERIOD 1000", timeout=10)
    c.cmd("PING")
    st = c.cmd("STATUS")
    if st:
        c.check("gateway Wi-Fi up", st.get("data", {}).get("wifi_up") is True)
    m = c.wait(lambda m: is_telemetry(m) and m.get("state") == "LINKED", 20)
    c.check("LINKED telemetry received", m is not None)
    if m:
        names = {s["name"] for s in m.get("samples", [])}
        c.check("all four sensors reported", {"temp_chip", "adc_mv", "light_lux", "ir_prox"} <= names, str(names))
    mark = c.rec.mark()
    c.sleep(5)
    tel = c.rec.since(mark, "telemetry")
    c.metrics["telemetry_in_5s"] = len(tel)
    c.check("telemetry rate ~1 Hz", 3 <= len(tel) <= 7, f"{len(tel)} frames in 5 s")
    rtts = [t["rtt_ms"] for t in tel if t.get("rtt_ms") is not None]
    if rtts:
        c.metrics["rtt_ms_max"] = max(rtts)
        c.check("ACK RTT under 250 ms", max(rtts) < 250, f"max {max(rtts)} ms")


@scenario("seq_integrity", "No gaps or duplicates reach the host on a clean link")
def s_seq_integrity(c: Ctx) -> None:
    c.cmd("FAULT NONE")
    c.cmd("STATS RESET")
    mark = c.rec.mark()
    c.sleep(10)
    seqs = [m["seq"] for m in c.rec.since(mark) if m.get("type") in ("telemetry", "event")]
    c.check("frames received", len(seqs) >= 7, f"{len(seqs)} frames")
    c.check("no duplicate delivered", len(seqs) == len(set(seqs)))
    s = c.stats()
    errs = sum(s.get("err", {}).values())
    c.check("no decode errors", errs == 0, json.dumps(s.get("err")))


@scenario("drop_ack_30", "30% of ACKs dropped: retransmissions are deduplicated, nothing is lost")
def s_drop_ack(c: Ctx) -> None:
    c.cmd("FAULT NONE")
    c.cmd("STATS RESET")
    mark = c.rec.mark()
    c.cmd("FAULT DROP_ACK 30")
    c.sleep(20)
    c.cmd("FAULT NONE")
    c.sleep(5)
    s = c.stats()
    tel = c.rec.since(mark, "telemetry")
    seqs = [m["seq"] for m in tel]
    c.metrics.update(dropped_acks=s["fault"]["dropped_acks"], duplicates_filtered=s["dup"], delivered=len(tel))
    c.check("ACKs were dropped", s["fault"]["dropped_acks"] > 0)
    c.check("gateway filtered duplicates", s["dup"] > 0, f"dup={s['dup']}")
    c.check("no duplicate reached the host", len(seqs) == len(set(seqs)))
    gaps = sum(1 for a, b in zip(seqs, seqs[1:]) if b - a > 1 and not any(
        m.get("type") == "event" and a < m["seq"] < b for m in c.rec.since(mark)))
    c.check("no telemetry lost", gaps == 0, f"{gaps} gaps")


@scenario("corrupt_30", "30% of frames get a bit flipped: CRC rejects every one, firmware keeps running")
def s_corrupt(c: Ctx) -> None:
    c.cmd("FAULT NONE")
    c.cmd("STATS RESET")
    c.cmd("FAULT CORRUPT 30")
    c.sleep(15)
    c.cmd("FAULT NONE")
    c.sleep(3)
    s = c.stats()
    errs = s.get("err", {})
    c.metrics.update(corrupted=s["fault"]["corrupted"], rejected=sum(errs.values()))
    c.check("frames were corrupted", s["fault"]["corrupted"] > 0)
    c.check("every corrupted frame rejected", sum(errs.values()) == s["fault"]["corrupted"],
            f"corrupted={s['fault']['corrupted']} rejected={json.dumps(errs)}")
    c.cmd("PING")
    m = c.wait(is_telemetry, 5)
    c.check("telemetry continues", m is not None)


@scenario("blackout_recovery", "8 s blackout drives Node A to DEGRADED, then back to LINKED")
def s_blackout(c: Ctx) -> None:
    c.cmd("FAULT NONE")
    c.wait(lambda m: is_telemetry(m) and m.get("state") == "LINKED", 20)
    mark = c.rec.mark()
    t0 = time.monotonic()
    c.cmd("FAULT BLACKOUT 8000")
    deg = c.wait(state_event("DEGRADED"), 25, mark)
    c.check("DEGRADED reported", deg is not None)
    rec = c.wait(state_event("LINKED"), 25, mark)
    c.check("recovered to LINKED", rec is not None)
    if rec:
        c.metrics["recovery_s"] = round(time.monotonic() - t0, 1)
    s = c.stats()
    c.check("blackout dropped traffic", s["fault"]["blackout_drops"] > 0)


@scenario("inject", "Injected value is reported, flagged, and cleared on command")
def s_inject(c: Ctx) -> None:
    c.cmd("FAULT NONE")
    c.cmd("INJECT light 4242.5 0", timeout=10)

    def light(m: Message) -> dict | None:
        return next((s for s in m.get("samples", []) if s.get("name") == "light_lux"), None)

    m = c.wait(lambda m: is_telemetry(m) and (light(m) or {}).get("inj") is True, 6)
    c.check("override visible", m is not None)
    if m:
        c.check("value exact", abs(light(m)["v"] - 4242.5) < 0.01, str(light(m)))
    c.cmd("CMD CLEAR light", timeout=10)
    m = c.wait(lambda m: is_telemetry(m) and (light(m) or {}).get("inj") is False, 6)
    c.check("override cleared", m is not None)


@scenario("period_change", "Telemetry period follows CMD PERIOD; out-of-range values are rejected")
def s_period(c: Ctx) -> None:
    c.cmd("FAULT NONE")
    c.cmd("CMD PERIOD 250", timeout=10)
    c.sleep(1)
    mark = c.rec.mark()
    c.sleep(5)
    n = len(c.rec.since(mark, "telemetry"))
    c.metrics["frames_5s_at_250ms"] = n
    c.check("~4 Hz at 250 ms", 14 <= n <= 24, f"{n} frames in 5 s")
    c.cmd("CMD PERIOD 1000", timeout=10)
    c.cmd("CMD PROFILE 9", expect_ok=False)  # unknown profile
    c.cmd("CMD LED 7", expect_ok=False, timeout=10)  # out of range: rejected before reaching Node A


@scenario("sensor_fault", "FAILING profile raises SENSOR_FAULT; NORMAL clears it")
def s_sensor_fault(c: Ctx) -> None:
    c.cmd("FAULT NONE")
    mark = c.rec.mark()
    c.cmd("CMD PROFILE FAILING", timeout=10)
    f = c.wait(lambda m: m.get("code") == "SENSOR_FAULT" and m.get("faulted") is True, 15, mark)
    c.check("fault raised", f is not None, (f or {}).get("sensor", ""))
    c.cmd("CMD PROFILE NORMAL", timeout=10)
    f = c.wait(lambda m: m.get("code") == "SENSOR_FAULT" and m.get("faulted") is False, 15, mark)
    c.check("fault cleared", f is not None)


@scenario("node_reboot", "Rebooted sensor node reports BOOT, relinks, and its seq restart is not filtered")
def s_reboot(c: Ctx) -> None:
    c.cmd("FAULT NONE")
    mark = c.rec.mark()
    c.cmd("CMD REBOOT", timeout=10)
    boot = c.wait(lambda m: m.get("code") == "BOOT", 40, mark)
    c.check("BOOT event", boot is not None)
    if boot:
        c.check("software reset reason", boot.get("reset_reason") in ("software", "sw"), boot.get("reset_reason"))
    m = c.wait(lambda m: is_telemetry(m) and m.get("state") == "LINKED", 40, mark)
    c.check("relinked", m is not None)
    c.cmd("CMD PERIOD 1000", timeout=10)


@scenario("bad_input", "Malformed host commands are rejected without side effects")
def s_bad_input(c: Ctx) -> None:
    for bad in ("FLY", "FAULT DROP_ACK 400", "INJECT nosuch 1", 'WIFI "unterminated', "CMD PERIOD 5"):
        c.cmd(bad, expect_ok=False)
    c.link.send_raw("X" * 400)  # over-long line
    c.sleep(0.5)
    c.cmd("PING")
    m = c.wait(is_telemetry, 5)
    c.check("telemetry continues", m is not None)


DEFAULT_ORDER = ["link_up", "seq_integrity", "bad_input", "inject", "period_change", "sensor_fault",
                 "drop_ack_30", "corrupt_30", "blackout_recovery", "node_reboot"]


# ------------------------------------------------------------------------------------------------
# Runner
# ------------------------------------------------------------------------------------------------


def run(link: GatewayLink, names: list[str], speed: float = 1.0, log: Callable[[str], None] = print,
        seed: int | None = None) -> list[ScenarioResult]:
    rec = Recorder(link)
    results: list[ScenarioResult] = []
    try:
        if seed is not None:
            link.request(f"SEED {seed}")
        for name in names:
            desc, fn = SCENARIOS[name]
            log(f"▶ {name}: {desc}")
            c = Ctx(link, rec, speed)
            t0 = time.monotonic()
            err = ""
            try:
                fn(c)
            except Exception as e:  # a scenario bug must not abort the whole run
                err = f"{type(e).__name__}: {e}"
            try:
                link.request("FAULT NONE", 3)
            except TimeoutError:
                pass
            passed = not err and bool(c.checks) and all(ch.ok for ch in c.checks)
            r = ScenarioResult(name, desc, passed, round(time.monotonic() - t0, 1), c.checks, c.metrics, err)
            results.append(r)
            for ch in c.checks:
                log(f"   {'✔' if ch.ok else '✘'} {ch.name}{'  — ' + ch.detail if ch.detail and not ch.ok else ''}")
            if err:
                log(f"   ✘ error: {err}")
            log(f"   {'PASS' if passed else 'FAIL'} ({r.duration_s}s)")
    finally:
        rec.close()
    return results


def write_reports(results: list[ScenarioResult], out_dir: Path, target: str) -> tuple[Path, Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    meta = dict(target=target, host=platform.platform(), python=platform.python_version(),
                started=time.strftime("%Y-%m-%dT%H:%M:%S"), passed=sum(r.passed for r in results), total=len(results))
    jpath = out_dir / f"report-{stamp}.json"
    jpath.write_text(json.dumps(dict(meta=meta, results=[asdict(r) for r in results]), indent=2))

    lines = [f"# HIL test report — {meta['started']}", "",
             f"Target: `{target}` · Host: {meta['host']} · **{meta['passed']}/{meta['total']} passed**", "",
             "| Scenario | Result | Time | Metrics |", "|---|---|---|---|"]
    for r in results:
        metrics = ", ".join(f"{k}={v}" for k, v in r.metrics.items())
        lines.append(f"| `{r.name}` | {'✅ PASS' if r.passed else '❌ FAIL'} | {r.duration_s}s | {metrics} |")
    for r in results:
        lines += ["", f"## {r.name}", "", r.description, ""]
        lines += [f"- {'✅' if ch.ok else '❌'} {ch.name}" + (f" — {ch.detail}" if ch.detail else "") for ch in r.checks]
        if r.error:
            lines.append(f"- ❌ error: `{r.error}`")
    mpath = out_dir / f"report-{stamp}.md"
    mpath.write_text("\n".join(lines) + "\n")
    return jpath, mpath
