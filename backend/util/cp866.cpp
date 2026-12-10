// SPDX-License-Identifier: MIT
#include "util/cp866.h"

namespace util {

uint8_t cp866_from_cp437(uint8_t c) {
    if (c < 0x20) return ' ';
    if (c < 0x7f || (c >= 0xb0 && c < 0xe0)) return c;
    return '?';
}

uint8_t cp866(uint16_t unit) {
    if (unit < 0x20) return ' ';
    if (unit < 0x7f) return static_cast<uint8_t>(unit);
    if (unit >= 0x410 && unit < 0x440) return static_cast<uint8_t>(0x80 + (unit - 0x410));
    if (unit >= 0x440 && unit < 0x450) return static_cast<uint8_t>(0xe0 + (unit - 0x440));
    if (unit == 0x401) return 0xf0;
    if (unit == 0x451) return 0xf1;
    return '?';
}

} // namespace util
