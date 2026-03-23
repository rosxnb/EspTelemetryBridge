# EspTelemetryBridge

Dual-ESP32 wireless telemetry bridge with a macOS hardware-in-the-loop test bench.

* **Node A** (ESP32-C6): sensor node — OLED, PWM LED, on-die temperature, ADC, virtual light/IR sensors,
  BLE provisioning, UDP telemetry with ACK/retransmit.
* **Node B** (ESP32): Wi-Fi ↔ USB-serial gateway with fault injection.
* **tbhost** (Python): monitor, logger and automated test runner.

Status: work in progress.
