# tbhost

The host tools for EspTelemetryBridge. They talk to Node B over USB serial using JSON lines, and
to Node A over BLE for provisioning.

```sh
python3 -m venv .venv
.venv/bin/pip install -e ".[dev,ble]"     # ble extra = bleak, needed for ble-scan/provision
```

Every serial command accepts these options:

| Option | Meaning |
|---|---|
| `--port` | The serial port, e.g. `/dev/cu.usbserial-0001`. CP210x, CH340 and FTDI bridges are auto-detected. |
| `--sim` | Use the built-in simulator instead of hardware. |
| `--seed` | Seed for reproducible fault and simulator randomness. |

| Command | What it does |
|---|---|
| `tbhost monitor` | Live dashboard, and logs to `logs/session-*.jsonl` and `logs/telemetry-*.csv` (`--no-log`, `--raw`). |
| `tbhost log [--type T] [--duration S]` | Prints JSON lines to stdout, pipe-friendly (`\| jq`). |
| `tbhost send CMD...` | Sends gateway commands and prints the responses. Exits with 1 if any fails. |
| `tbhost test [SCENARIO...]` | Runs the HIL scenarios (`--list`, `--speed`, `--report-dir`). |
| `tbhost sim` | Runs the simulator on a pseudo-terminal for other tools to attach to. |
| `tbhost ble-scan` | Lists Node A devices in provisioning mode. |
| `tbhost provision --ssid S` | Sends Wi-Fi credentials over BLE and waits for *connected*. |
| `tbhost decode HEX` | Decodes a raw TB frame. |

Some gateway commands (send `HELP` for the full list):

```sh
tbhost send STATUS "STATS RESET"
tbhost send "FAULT DROP_ACK 30"   # drop 30% of ACKs (also DROP_PKT, CORRUPT, BLACKOUT <ms>, NONE)
tbhost send "INJECT light 1500 10"  # force light_lux = 1500 for 10 s
tbhost send "CMD PERIOD 500" "CMD PROFILE NOISY" "CMD LED BREATHE"
```

## Modules

| Module | Purpose |
|---|---|
| `protocol.py` | Reference codec, byte-identical to the C++ (checked against golden vectors). |
| `link.py` | `GatewayLink`: serial reader thread, `#id` request/response, listeners. `Recorder`: buffered `wait_for`. |
| `sim.py` | `SimBench`: simulated Node A and Node B exchanging real frames over a lossy "air", served on a pty. |
| `scenarios.py` | HIL scenarios and JSON/Markdown reports. |
| `monitor.py` | Dashboard (ANSI only) and the CSV/JSONL logger. |
| `ble_provision.py` | `bleak` client for the provisioning GATT service. |

## Tests

```sh
.venv/bin/pytest -q                 # ~6 s
TB_SLOW=1 .venv/bin/pytest -q       # also runs all 10 scenarios on the simulator (~90 s)
```
