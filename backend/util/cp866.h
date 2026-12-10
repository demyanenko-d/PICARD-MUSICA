// SPDX-License-Identifier: MIT
#pragma once

// Текст в CP866 - кодировку экрана Ugly Player и плагина.

#include <cstdint>

namespace util {

// Символ UTF-16 в CP866: коды до 0x20 - пробел, ASCII как есть, А-я и Ёё -
// по таблице CP866, прочее (и 0x7F) - '?'.
uint8_t cp866(uint16_t unit);

// Байт строки трекера (CP437) в CP866: ASCII и псевдографика 0xB0-0xDF
// совпадают, управляющие - пробел, прочее - '?'.
uint8_t cp866_from_cp437(uint8_t c);

} // namespace util
