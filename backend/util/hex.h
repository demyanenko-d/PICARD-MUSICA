// SPDX-License-Identifier: MIT
#pragma once

// Шестнадцатеричная цифра для печати: заглавные, как в журналах и именах;
// и обратно - значение цифры при разборе.

#include <cstdint>

namespace util {

inline constexpr char kHexDigits[] = "0123456789ABCDEF";

constexpr char hex_digit(uint32_t v) {
    return kHexDigits[v & 0xfu];
}

// Значение цифры c (0-9, a-f, A-F); -1 - не шестнадцатеричная цифра.
constexpr int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

} // namespace util
