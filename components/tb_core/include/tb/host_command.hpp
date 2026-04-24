#pragma once
// Parser for the text commands the macOS host sends to Node B.
// Pure and allocation-free so it can be fuzzed on the host: any input line yields either a valid
// command or HostCmd::Invalid with a human-readable error, never undefined behaviour.

#include <cstdint>

#include "tb/fault_injector.hpp"
#include "tb/protocol.hpp"

namespace tb {

enum class HostCmd : uint8_t {
    Invalid,
    Help,
    Ping,
    Status,
    Stats,
    StatsReset,
    Wifi,      // store gateway Wi-Fi credentials and reconnect
    Fault,     // set fault injection mode
    Seed,      // reseed the fault injector PRNG (reproducible runs)
    NodeCmd,   // forward a tb::Command to Node A (INJECT and CMD ...)
    Reboot,    // reboot Node B itself
};

struct HostCommand {
    HostCmd type = HostCmd::Invalid;
    int32_t id = -1;  // from an optional "#<id>" prefix, echoed in the response
    const char* name = "";
    char error[48] = {};

    char ssid[33] = {};
    char pass[65] = {};

    FaultMode fault = FaultMode::None;
    uint8_t pct = 0;
    uint32_t duration_ms = 0;

    uint32_t seed = 0;
    Command node_cmd{};
};

/// Parse one line (without the trailing newline). Returns true if out.type != Invalid.
bool parseHostCommand(const char* line, HostCommand& out);

/// Accepts "1".."4" or names (temp_chip/temp, adc_mv/adc, light_lux/light/lux, ir_prox/ir).
bool parseSensor(const char* s, uint8_t& id);

}  // namespace tb
