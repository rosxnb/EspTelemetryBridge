#pragma once
// Kconfig values as typed constants plus compile-time pin sanity checks.

#include <cstdint>

#include "sdkconfig.h"

namespace cfg
{

constexpr uint8_t kNodeId = CONFIG_TB_NODE_ID;
constexpr uint8_t kFwMajor = 1;
constexpr uint8_t kFwMinor = 0;

constexpr int kI2cSda = CONFIG_TB_I2C_SDA_GPIO;
constexpr int kI2cScl = CONFIG_TB_I2C_SCL_GPIO;
constexpr uint32_t kI2cHz = CONFIG_TB_I2C_FREQ_HZ;
constexpr uint8_t kOledAddr = CONFIG_TB_OLED_I2C_ADDR;
#if CONFIG_TB_OLED_ROTATE_180
constexpr bool kOledRotate = true;
#else
constexpr bool kOledRotate = false;
#endif
constexpr int kLedGpio = CONFIG_TB_LED_GPIO;
#if CONFIG_TB_LED_ACTIVE_LOW
constexpr bool kLedActiveLow = true;
#else
constexpr bool kLedActiveLow = false;
#endif
constexpr int kAdcGpio = CONFIG_TB_ADC_GPIO;
constexpr int kButtonGpio = CONFIG_TB_BUTTON_GPIO;
constexpr uint32_t kSamplePeriodMs = CONFIG_TB_SAMPLE_PERIOD_MS;
constexpr int kAdcOversample = CONFIG_TB_ADC_OVERSAMPLE;
constexpr uint32_t kVirtualDayMs = CONFIG_TB_VIRTUAL_DAY_S * 1000u;

constexpr uint16_t kGatewayPort = CONFIG_TB_DISCOVERY_PORT;
constexpr uint16_t kDataPort = CONFIG_TB_DATA_PORT;
constexpr uint32_t kTelemetryPeriodMs = CONFIG_TB_TELEMETRY_PERIOD_MS;
constexpr uint32_t kAckTimeoutMs = CONFIG_TB_ACK_TIMEOUT_MS;
constexpr uint8_t kMaxRetries = CONFIG_TB_MAX_RETRIES;
constexpr uint8_t kMaxInFlight = CONFIG_TB_MAX_IN_FLIGHT;
static_assert(kGatewayPort != kDataPort, "gateway and local UDP ports must differ");

/// Pins an application must not claim on this chip: strapping, USB-JTAG, SPI flash, console UART.
constexpr bool isReservedPin(int g)
{
#if CONFIG_IDF_TARGET_ESP32C6
    return g == 4 || g == 5 || g == 8 || g == 9 || g == 15 || g == 12 || g == 13 || g == 16 || g == 17 ||
           (g >= 24 && g <= 30);
#else
    return false;
#endif
}

static_assert(!isReservedPin(kI2cSda) && !isReservedPin(kI2cScl), "I2C pins collide with a reserved pin");
static_assert(!isReservedPin(kLedGpio), "LED pin collides with a reserved pin");
static_assert(!isReservedPin(kAdcGpio), "ADC pin collides with a reserved pin");
static_assert(kI2cSda != kI2cScl && kLedGpio != kI2cSda && kLedGpio != kI2cScl && kAdcGpio != kLedGpio,
              "pin assignments overlap");
#if CONFIG_TB_IR_GPIO_MODULE
static_assert(!isReservedPin(CONFIG_TB_IR_GPIO), "IR pin collides with a reserved pin");
#endif
// The button may deliberately be the on-board BOOT key (GPIO9): it is only read as an input after
// the boot ROM has sampled the strapping value, so it is exempt from the check above.

}  // namespace cfg
