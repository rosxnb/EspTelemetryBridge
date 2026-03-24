#pragma once
#include <cstddef>
#include <cstdint>

namespace tb {

/// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, xorout 0.
/// Check value: crc16Ccitt("123456789") == 0x29B1.
uint16_t crc16Ccitt(const uint8_t* data, size_t len, uint16_t crc = 0xFFFF);

}  // namespace tb
