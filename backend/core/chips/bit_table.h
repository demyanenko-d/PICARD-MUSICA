// SPDX-License-Identifier: MIT
#pragma once

// Таблица битов в массиве байт: бит i - разряд i % 8 байта i / 8.

#include <cstdint>

namespace soundsinth::chips {

constexpr void bit_set(uint8_t* bits, uint32_t i) {
    bits[i >> 3] = static_cast<uint8_t>(bits[i >> 3] | (1u << (i & 7u)));
}

constexpr uint8_t bit_at(const uint8_t* bits, uint32_t i) {
    return static_cast<uint8_t>((bits[i >> 3] >> (i & 7u)) & 1u);
}

} // namespace soundsinth::chips
