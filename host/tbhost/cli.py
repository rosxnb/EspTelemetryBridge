"""tbhost command-line entry point."""

from __future__ import annotations

import argparse
import json
import sys
from dataclasses import asdict

from . import __version__
from . import protocol as p


def cmd_decode(args: argparse.Namespace) -> int:
    """Decode a frame given as hex (spaces/colons allowed) and print it as JSON."""
    raw = bytes.fromhex(args.hex.replace(":", "").replace(" ", ""))
    try:
        frame = p.decode_frame(raw)
    except p.DecodeError as e:
        print(json.dumps({"ok": False, "error": e.code}))
        return 1
    body = frame.body()
    out = {
        "ok": True,
        "type": p.MsgType(frame.msg_type).name,
        "flags": frame.flags,
        "node_id": frame.node_id,
        "seq": frame.seq,
        "uptime_ms": frame.uptime_ms,
        "payload": {k: (v.hex() if isinstance(v, bytes) else v) for k, v in asdict(body).items()},
    }
    print(json.dumps(out, indent=2))
    return 0


def cmd_ble_scan(args: argparse.Namespace) -> int:
    import asyncio

    from . import ble_provision as bp

    nodes = asyncio.run(bp.scan(args.timeout))
    if not nodes:
        print("no nodes in provisioning mode found")
        return 1
    for name, addr, rssi in nodes:
        print(f"{name:<18} {addr}  {rssi} dBm")
    return 0


def cmd_provision(args: argparse.Namespace) -> int:
    import asyncio
    import getpass

    from . import ble_provision as bp

    password = args.password if args.password is not None else getpass.getpass("Wi-Fi password: ")
    st = asyncio.run(bp.provision(args.ssid, password, args.address, args.timeout))
    print(json.dumps(st.__dict__))
    return 0 if st.prov_state == "connected" else 1


# ------------------------------------------------------------------------------------------------
# Serial-side commands (real Node B, or --sim for the built-in simulator)
# ------------------------------------------------------------------------------------------------


def _open(args: argparse.Namespace):
    """Return (link, bench_or_None). With --sim a simulated bench is started on a pty."""
    from .link import GatewayLink

    bench = None
    port = args.port
    if args.sim:
        from .sim import SimBench

        bench = SimBench(seed=args.seed or 1).start()
        port = bench.port
    elif not port:
        port = _guess_port()
        if not port:
            raise SystemExit("no serial port found: pass --port /dev/cu.usbserial-XXXX (or --sim)")
    return GatewayLink(port, args.baud), bench


def _guess_port() -> str | None:
    from serial.tools import list_ports

    # CP210x / CH340 / FTDI bridges on classic ESP32 DevKits
    for pi in list_ports.comports():
        if pi.vid in (0x10C4, 0x1A86, 0x0403) or "usbserial" in pi.device or "SLAB" in pi.device:
            return pi.device.replace("/dev/tty.", "/dev/cu.")
    return None


def _close(link, bench) -> None:
    link.close()
    if bench:
        bench.stop()


def cmd_monitor(args: argparse.Namespace) -> int:
    import time
    from pathlib import Path

    from .monitor import Dashboard, Logger

    link, bench = _open(args)
    dash = Dashboard()
    link.subscribe(dash)
    logger = None
    if not args.no_log:
        logger = Logger(Path(args.log_dir))
        link.subscribe(logger)
    try:
        while True:
            if args.raw:
                time.sleep(0.5)
            else:
                dash.draw()
                time.sleep(0.5)
    except KeyboardInterrupt:
        pass
    finally:
        _close(link, bench)
        if logger:
            logger.close()
            print(f"\nlogged {logger.lines} lines -> {logger.jsonl_path}, {logger.csv_path}")
    return 0


def cmd_log(args: argparse.Namespace) -> int:
    """Print every JSON line (optionally filtered by type) for a duration; pipe-friendly."""
    import time

    link, bench = _open(args)
    types = set(args.type or [])

    def show(m):
        if not types or m.get("type") in types:
            m.pop("_rx", None)
            print(json.dumps(m, separators=(",", ":")), flush=True)

    link.subscribe(show)
    try:
        time.sleep(args.duration if args.duration > 0 else 1e9)
    except KeyboardInterrupt:
        pass
    finally:
        _close(link, bench)
    return 0


def cmd_send(args: argparse.Namespace) -> int:
    import time

    link, bench = _open(args)
    try:
        if bench:
            time.sleep(2.5)  # let the simulated node link up first
        ok = True
        for command in args.command:
            try:
                r = link.request(command, args.timeout)
            except TimeoutError as e:
                print(json.dumps({"cmd": command, "ok": False, "err": str(e)}))
                ok = False
                continue
            r.pop("_rx", None)
            print(json.dumps(r, indent=2 if args.pretty else None))
            ok &= bool(r.get("ok"))
        return 0 if ok else 1
    finally:
        _close(link, bench)


def cmd_test(args: argparse.Namespace) -> int:
    import time
    from pathlib import Path

    from . import scenarios as sc

    if args.list:
        for name in sc.DEFAULT_ORDER:
            print(f"{name:<18} {sc.SCENARIOS[name][0]}")
        return 0
    names = args.scenario or sc.DEFAULT_ORDER
    unknown = [n for n in names if n not in sc.SCENARIOS]
    if unknown:
        raise SystemExit(f"unknown scenario(s): {', '.join(unknown)} (see --list)")
    link, bench = _open(args)
    try:
        time.sleep(2.0 if bench else 1.0)
        results = sc.run(link, names, speed=args.speed, seed=args.seed)
    finally:
        _close(link, bench)
    target = "simulator" if bench else (args.port or "serial")
    jpath, mpath = sc.write_reports(results, Path(args.report_dir), target)
    passed = sum(r.passed for r in results)
    print(f"\n{passed}/{len(results)} scenarios passed — reports: {jpath}, {mpath}")
    return 0 if passed == len(results) else 1


def cmd_sim(args: argparse.Namespace) -> int:
    """Run the simulator standalone so other tools (screen, minicom, tbhost --port) can attach."""
    import time

    from .sim import SimBench

    bench = SimBench(seed=args.seed or 1).start()
    print(f"simulated Node B on {bench.port}  (Ctrl-C to stop)", flush=True)
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        pass
    finally:
        bench.stop()
    return 0


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(prog="tbhost", description="EspTelemetryBridge host tools")
    ap.add_argument("--version", action="version", version=f"tbhost {__version__}")
    sub = ap.add_subparsers(dest="cmd", required=True)

    d = sub.add_parser("decode", help="decode a TB frame from hex")
    d.add_argument("hex")
    d.set_defaults(func=cmd_decode)

    bs = sub.add_parser("ble-scan", help="list Node A devices advertising BLE provisioning")
    bs.add_argument("--timeout", type=float, default=5.0)
    bs.set_defaults(func=cmd_ble_scan)

    pv = sub.add_parser("provision", help="send Wi-Fi credentials to Node A over BLE")
    pv.add_argument("--ssid", required=True)
    pv.add_argument("--password", help="omit to be prompted (keeps it out of shell history)")
    pv.add_argument("--address", help="BLE address/UUID; default: strongest advertising node")
    pv.add_argument("--timeout", type=float, default=40.0)
    pv.set_defaults(func=cmd_provision)

    def serial_opts(sp: argparse.ArgumentParser) -> None:
        sp.add_argument("--port", help="Node B serial port, e.g. /dev/cu.usbserial-0001 (auto-detected)")
        sp.add_argument("--baud", type=int, default=115200)
        sp.add_argument("--sim", action="store_true", help="use the built-in simulator instead of hardware")
        sp.add_argument("--seed", type=int, help="seed for simulator / gateway fault RNG (reproducible runs)")

    mo = sub.add_parser("monitor", help="live dashboard; logs JSONL + telemetry CSV")
    serial_opts(mo)
    mo.add_argument("--log-dir", default="logs")
    mo.add_argument("--no-log", action="store_true")
    mo.add_argument("--raw", action="store_true", help="no dashboard (only logging)")
    mo.set_defaults(func=cmd_monitor)

    lg = sub.add_parser("log", help="print gateway JSON lines to stdout")
    serial_opts(lg)
    lg.add_argument("--type", action="append", help="only these message types (repeatable)")
    lg.add_argument("--duration", type=float, default=0, help="seconds (0 = until Ctrl-C)")
    lg.set_defaults(func=cmd_log)

    se = sub.add_parser("send", help="send gateway commands and print responses")
    serial_opts(se)
    se.add_argument("command", nargs="+", help='e.g. "STATUS" "FAULT DROP_ACK 30" "CMD PERIOD 500"')
    se.add_argument("--timeout", type=float, default=5.0)
    se.add_argument("--pretty", action="store_true")
    se.set_defaults(func=cmd_send)

    te = sub.add_parser("test", help="run automated HIL scenarios, write JSON + Markdown reports")
    serial_opts(te)
    te.add_argument("scenario", nargs="*", help="scenario names (default: all)")
    te.add_argument("--list", action="store_true")
    te.add_argument("--speed", type=float, default=1.0, help="timeout multiplier for slow networks")
    te.add_argument("--report-dir", default="reports")
    te.set_defaults(func=cmd_test)

    sm = sub.add_parser("sim", help="run the two-node simulator on a pseudo-terminal")
    sm.add_argument("--seed", type=int)
    sm.set_defaults(func=cmd_sim)
    return ap


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
