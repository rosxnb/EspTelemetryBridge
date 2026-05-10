# EspTelemetryBridge

A dual-ESP32 wireless telemetry bridge with a macOS hardware-in-the-loop (HIL) test bench.
It is written against ESP-IDF v6.1 in C++17, uses FreeRTOS and no Arduino framework, and has a
Python host.

```
 ┌───────── Node A: ESP32-C6 ─────────┐   Wi-Fi / UDP    ┌──── Node B: ESP32 ─────┐  USB   ┌──── macOS ────┐
 │ sensors → hub → link FSM → UDP     │ ───telemetry──▶  │ fault inj → validate → │ serial │ tbhost        │
 │ OLED, PWM LED, button, BLE prov.   │ ◀──ACK / cmd───  │ dedup → ACK → JSON     │ ◀────▶ │ monitor, log, │
 └────────────────────────────────────┘  binary, CRC16   └────────────────────────┘  JSON  │ HIL scenarios │
                                                                                            └───────────────┘
```

* **Node A (ESP32-C6), the sensor node:**
  * Samples on-die temperature, the ADC, light (virtual, LDR or BH1750) and IR (virtual or GPIO module).
  * Shows status on an SSD1306 OLED and signals its link state through PWM LED patterns.
  * Gets Wi-Fi credentials through a custom NimBLE GATT provisioning service.
  * Sends telemetry over UDP using its own binary protocol: ACKs, adaptive retransmission, and
    a link state machine that degrades and recovers.
* **Node B (classic ESP32), the gateway:**
  * Validates and deduplicates frames and ACKs them.
  * Forwards everything to the Mac as JSON lines and relays commands back to Node A reliably.
  * Can deliberately inject faults (drop ACKs, drop packets, corrupt bits, blackout) so the link
    can be tested.
* **tbhost (Python), the host tool:**
  * A live monitor with CSV/JSONL logging, a command sender, and BLE provisioning.
  * An automated scenario runner that writes pass/fail reports.
  * A built-in two-node simulator, so the whole test suite also runs in CI without hardware.

## Repository layout

```
components/
  tb_protocol/   wire format: frame codec, CRC16-CCITT, payload structs (pure C++, host-testable)
  tb_core/       logic without IDF: link FSM, ACK tracker, seq window, fault injector,
                 LED patterns, framebuffer, virtual sensors, host command parser, JSON writer
  tb_platform/   thin IDF glue: NVS, Wi-Fi STA, UDP socket, boot/crash info, task watchdog
node_a/          ESP32-C6 firmware (sensor node)
node_b/          ESP32 firmware (gateway)
host/            tbhost Python package + pytest
tests/host/      C++ unit, fuzz and simulation tests for tb_protocol/tb_core (runs on the Mac)
tools/           build_all.sh
```

Everything that decides behaviour lives in `tb_core`/`tb_protocol`, which have no ESP-IDF includes
and are tested on the host. The firmware tasks are thin event loops around them.

## Hardware

| Part | Role | Required |
|---|---|---|
| ESP32-C6-DevKitC-1 | Node A | yes |
| ESP32-DevKitC (classic ESP32, CP210x/CH340 USB-UART) | Node B | yes |
| 2.4 GHz WPA2/WPA3-PSK network, both nodes on the same subnet | both | yes |
| SSD1306 128×64 I²C OLED (0x3C) | Node A display | optional |
| LED + 330 Ω | Node A status | optional |
| Potentiometer, or LDR + 10 kΩ divider | ADC / light | optional |
| BH1750 lux sensor (I²C 0x23) | light | optional |
| IR obstacle module (digital out) | IR presence | optional |

With nothing attached, Node A runs on its on-die temperature sensor and virtual light/IR sources.
Missing peripherals are detected at boot and skipped. Virtual samples carry a `SIMULATED` flag all
the way to the host CSV.

Default Node A pins (all configurable under `idf.py -C node_a menuconfig` → *TB Node A*):

| Signal | GPIO |
|---|---|
| I²C SDA / SCL (OLED, BH1750) | 6 / 7 |
| Status LED (LEDC PWM) | 19 |
| ADC input (ADC1_CH3) | 3 |
| LDR divider (LDR mode) | 2 |
| IR module DO | 20 |
| Button | 9 (on-board BOOT, input only after boot) |

A pin that collides with a strapping, USB, flash or console pin is rejected at compile time by
`static_assert`; the only exception is the on-board BOOT button, which is read only after boot. Power the OLED and IR module from 3V3. Node B needs no wiring: it uses only the
DevKit's USB-UART bridge at 115200 baud.

## Requirements (macOS)

* ESP-IDF **v6.1** ([install guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/get-started/)).
  Activate it in each shell with `. $IDF_PATH/export.sh`.
* CMake ≥ 3.22 and Ninja (both installed with ESP-IDF; `brew install cmake ninja` for the host tests).
* Python ≥ 3.10 for `tbhost`.

## Quick start without hardware

```sh
cd host
python3 -m venv .venv && .venv/bin/pip install -e ".[dev,ble]"
.venv/bin/tbhost test --sim            # 10 HIL scenarios against the simulator, ~90 s
.venv/bin/tbhost monitor --sim         # live dashboard on simulated nodes
```

## Build everything

```sh
. $IDF_PATH/export.sh
tools/build_all.sh        # host C++ tests, node_a, node_b, Python tests
```

Or step by step:

```sh
cmake -S tests/host -B build-host -G Ninja && cmake --build build-host && ctest --test-dir build-host
idf.py -C node_a build          # target esp32c6 comes from sdkconfig.defaults
idf.py -C node_b build          # target esp32
```

## Flash and run

Find the ports with `ls /dev/cu.*` and always use the `cu.` device, not `tty.`.
The C6's console is on its **UART** USB port.

```sh
# Node B (gateway): the port tbhost talks to
idf.py -C node_b -p /dev/cu.usbserial-0001 flash
# Node A (sensor node): flash and watch its log
idf.py -C node_a -p /dev/cu.usbmodem1101 flash monitor      # Ctrl-] to exit the monitor
# or: tools/flash.sh b [PORT]   /   tools/flash.sh a [PORT] --monitor
```

1. **Give Node B its Wi-Fi network.** Credentials are saved in NVS:
   ```sh
   cd host
   .venv/bin/tbhost send 'WIFI "My Network" "my password"' STATUS --pretty
   ```
2. **Provision Node A over BLE.** On first boot it has no credentials and advertises as
   `TB-NodeA-XXXX` (LED double-blink, OLED shows *PROVISIONING*):
   ```sh
   .venv/bin/tbhost ble-scan
   .venv/bin/tbhost provision --ssid "My Network"          # prompts for the password
   ```
   Node A connects, stores the credentials, stops BLE and reboots (`TB_PROV_REBOOT_AFTER`). Any
   generic BLE app such as nRF Connect works too.
   To skip BLE during development, set `TB_DEFAULT_SSID`/`TB_DEFAULT_PASSWORD` in `menuconfig`.
3. **Watch and test:**
   ```sh
   .venv/bin/tbhost monitor                 # dashboard; writes logs/session-*.jsonl + telemetry-*.csv
   .venv/bin/tbhost send "FAULT DROP_ACK 30" "CMD PERIOD 500" "INJECT light 1234.5 10"
   .venv/bin/tbhost test                    # all HIL scenarios on real hardware -> reports/
   .venv/bin/tbhost test blackout_recovery --speed 1.5
   ```

`--port` is auto-detected for CP210x/CH340/FTDI bridges; pass it explicitly when several boards
are plugged in.

### Node A at a glance

| LED pattern | Link state | Meaning |
|---|---|---|
| solid | BOOT | starting |
| double blink | PROVISIONING | waiting for BLE credentials |
| fast blink (4 Hz) | WIFI_CONNECTING | joining the AP |
| slow blink (1 Hz) | DISCOVERING | broadcasting for the gateway |
| slow breathe | LINKED | telemetry acknowledged |
| triple-blink bursts | DEGRADED | 3+ frames lost; recovers after 3 ACKs, rediscovers after 15 s |
| SOS | ERROR | unrecoverable init failure |

* **BOOT button:**
  * A short press cycles the OLED pages: STATUS, SENSORS, SYSTEM.
  * A long press (≥ 1.5 s) forgets the Wi-Fi credentials and returns to provisioning.
* **OLED STATUS page:** state, IP, gateway address, RSSI, ACK RTT, TX/ACK/retransmit/lost
  counters, a link-quality bar and the time spent in the current state.

## Wire protocol

Each UDP datagram carries one frame. All integers are little-endian and every field is
serialized explicitly; no struct is ever `memcpy`d onto the wire.

```
offset  size  field
0       2     magic        0x4254 ("TB")
2       1     version      1
3       1     msg_type     DISCOVER, DISCOVER_REPLY, TELEMETRY, ACK, EVENT, COMMAND
4       1     flags        bit0 ACK_REQ, bit1 RETRANSMIT
5       1     node_id
6       2     payload_len  0..200
8       4     seq          retransmits reuse it
12      4     uptime_ms
16      N     payload
16+N    2     crc16        CRC-16/CCITT-FALSE over bytes [0, 16+N)
```

Receivers check length, magic, version, declared length, CRC, type and payload size, in that
order, and count every rejection by reason. Telemetry carries up to 8 fixed-point samples
(`value × 1000`) plus link state, RSSI, free heap, smoothed RTT and lost-frame count. The same
codec exists in C++ (`components/tb_protocol`) and Python (`host/tbhost/protocol.py`), and both are
checked against shared golden vectors.

Node A finds Node B by broadcasting DISCOVER to UDP port 47800 with 1 s → 8 s backoff. If your
network blocks broadcasts, set `TB_GATEWAY_STATIC_IP` on Node A.

## Gateway commands

Node B emits one JSON object per line (`boot`, `telemetry`, `event`, `link`, `stats`, `resp`,
`log`) and accepts one text command per line. An optional `#<id>` prefix is echoed in the reply.

```
PING | STATUS | STATS [RESET] | HELP
WIFI <ssid> [password]
FAULT NONE | DROP_ACK <pct> | DROP_PKT <pct> | CORRUPT <pct> | BLACKOUT <ms>
SEED <n>
INJECT <sensor> <value> [hold_s]
CMD PERIOD <ms> | CLEAR [sensor] | LED <mode> | PROFILE <p> | REBOOT | FORGET_WIFI
REBOOT
```

`CMD …` is relayed to Node A as a COMMAND frame and answered when Node A ACKs or rejects it. See
[host/README.md](host/README.md) for the `tbhost` command reference.

## Testing

| Layer | What runs | Where |
|---|---|---|
| Protocol and core logic | 5 C++ suites: codec, link FSM, reliability (ACK tracker, seq window, fault injector), core helpers (LED patterns, framebuffer, virtual sensors), gateway logic (command parser, JSON writer). Includes 200k random-datagram fuzzing and 100k random command lines. | Mac or Linux, ASan + UBSan |
| Cross-language | C++ and Python encoders produce byte-identical golden vectors | Mac or Linux |
| Host tooling | pytest for the codec, serial link, simulator and scenarios | Mac or Linux |
| End-to-end | 10 HIL scenarios against the real boards or the built-in simulator | `tbhost test [--sim]` |
| Firmware | `node_a` and `node_b` built with ESP-IDF v6.1 | CI |

The HIL scenarios are `link_up`, `seq_integrity`, `bad_input`, `inject`, `period_change`,
`sensor_fault`, `drop_ack_30`, `corrupt_30`, `blackout_recovery` and `node_reboot`. Each one writes
a JSON and Markdown report to `reports/`.

To inspect a crash, read the core dump that Node A or Node B stored in flash:
`idf.py -C node_a -p PORT coredump-info`. The next boot also reports it to the host.

## Design highlights

* **Malformed input cannot crash either node.**
  * The decoder checks the length before the CRC and the CRC before the type, then checks
    each payload against the exact size its type requires.
  * Buffers are fixed-size and nothing is allocated on the receive path.
  * Host-side fuzzing covers 200k random datagrams, bit flips and truncations, plus 100k
    random host command lines.
* **No blocking calls in tasks.**
  * Every wait is bounded: `select()` ≤ 20 ms, queue timeouts, and a 5 ms cap on the serial
    mutex, after which the line is dropped and counted.
  * Every app task feeds the task watchdog (5 s, then panic).
  * Delayed reboots use `esp_timer` instead of `vTaskDelay`.
* **Reliability:**
  * Up to 4 frames in flight.
  * The retransmit timeout is RFC 6298-style: SRTT with Karn's rule and exponential backoff.
  * A 64-bit sliding window removes duplicates.
  * A sensor-node reboot is recognised by its BOOT event or by its uptime going backwards.
* **One serial writer.** Logs are captured and re-emitted as JSON, so the host never sees
  interleaved output.
* **Post-mortem:** a flash core dump, plus reset reason and boot counters in NVS, all reported to
  the host at boot.

## License

MIT, see [LICENSE](LICENSE).
