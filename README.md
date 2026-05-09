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

## Requirements (macOS)

* ESP-IDF **v6.1** ([install guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/get-started/)).
  Activate it in each shell with `. $IDF_PATH/export.sh`.
* CMake ≥ 3.22 and Ninja (both installed with ESP-IDF; `brew install cmake ninja` for the host tests).
* Python ≥ 3.10 for `tbhost`.
* Hardware: an ESP32-C6 DevKit and a classic ESP32 DevKit. Sensors and the OLED are optional.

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

Find the ports with `ls /dev/cu.*`.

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

## Expected behaviour per milestone

| Milestone | How to check | You should see |
|---|---|---|
| M0 protocol | `ctest --test-dir build-host`, `pytest` | 5/5 C++ suites pass, including 200k random-datagram fuzzing. The golden vectors produced by C++ and Python are byte-identical. |
| M1 Node A UI | flash Node A with `TB_DEMO_MODE=y` | The OLED shows live sensors and the LED walks through every state pattern. The button cycles pages. Unplugged peripherals are logged as warnings without halting. |
| M2 provisioning | `tbhost provision` | The status characteristic notifies *connecting* and then *connected*. The OLED shows the IP. After a reboot, Node A reconnects from NVS without BLE. |
| M3 link | Node A + Node B | Node A goes DISCOVERING → LINKED within ~2 s of getting an IP. `tbhost monitor` shows telemetry at 1 Hz with a few ms of RTT. |
| M4 gateway | `tbhost send "FAULT CORRUPT 30" STATS` | `fault.corrupted` equals the sum of `err.*`. Node B never resets, and `rx_error` lines name the reason. |
| M5 HIL | `tbhost test` (or `--sim`) | 10/10 PASS, with reports in `reports/report-*.md` and `.json`. |
| M6 hardening | panic Node A (e.g. a debugger write to a bad address) | After the reset, the BOOT event says `abnormal:true`. `idf.py coredump-info` prints the backtrace. |

## Documentation

* [host/README.md](host/README.md): tbhost command reference.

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
