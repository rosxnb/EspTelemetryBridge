#pragma once
// Gateway task: the single owner of Node B's UDP socket, peer state, fault injector and the
// reliable command channel to Node A. Host commands and Wi-Fi events reach it through a queue.

#include "tb/host_command.hpp"
#include "tb/wifi_sta.hpp"

void startGateway();

/// Called from the serial RX task for every complete line.
void gatewayPostLine(const char* line, void* ctx);
/// Called from the Wi-Fi event handler.
void gatewayPostWifi(tb::WifiEvent ev, uint8_t reason, void* ctx);
