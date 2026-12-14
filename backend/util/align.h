// SPDX-License-Identifier: MIT
#pragma once

// Выравнивание вверх.

#include <cstdint>

namespace util {

// Вверх до кратного a; a - степень двойки.
inline constexpr uint32_t align_up(uint32_t v, uint32_t a) {
    return (v + a - 1u) & ~(a - 1u);
}

} // namespace util
