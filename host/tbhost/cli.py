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


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(prog="tbhost", description="EspTelemetryBridge host tools")
    ap.add_argument("--version", action="version", version=f"tbhost {__version__}")
    sub = ap.add_subparsers(dest="cmd", required=True)

    d = sub.add_parser("decode", help="decode a TB frame from hex")
    d.add_argument("hex")
    d.set_defaults(func=cmd_decode)
    return ap


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
