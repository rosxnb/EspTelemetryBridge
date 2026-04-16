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
    return ap


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
