#pragma once

#include <cstdint>

#include "sdkconfig.h"

namespace cfg {
constexpr uint8_t kNodeId = CONFIG_TB_GW_NODE_ID;
constexpr uint8_t kFwMajor = 1;
constexpr uint8_t kFwMinor = 0;
constexpr uint16_t kPort = CONFIG_TB_GW_PORT;
constexpr int kBaud = CONFIG_TB_HOST_BAUD;
constexpr uint32_t kStatsPeriodMs = CONFIG_TB_STATS_PERIOD_MS;
constexpr uint32_t kPeerTimeoutMs = CONFIG_TB_PEER_TIMEOUT_MS;
constexpr uint32_t kCmdAckTimeoutMs = CONFIG_TB_CMD_ACK_TIMEOUT_MS;
constexpr uint8_t kCmdMaxRetries = CONFIG_TB_CMD_MAX_RETRIES;
}  // namespace cfg
