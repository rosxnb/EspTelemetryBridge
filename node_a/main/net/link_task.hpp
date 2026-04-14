#pragma once
// The link task owns tb::LinkFsm and every radio: Wi-Fi station, BLE provisioning and (M3) the UDP
// socket. Other tasks talk to it only through these posting functions (non-blocking queue sends).

#include <cstdint>

void startLinkTask();

/// Button long-press or host command: wipe credentials and re-enter provisioning.
void linkPostForget();
/// A sensor entered or left the faulted state (reported to the gateway as an EVENT).
void linkPostSensorFault(uint8_t sensor_id, bool faulted);
