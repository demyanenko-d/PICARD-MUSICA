// SPDX-License-Identifier: MIT
#pragma once

// Упаковщик Pack-Ice 2.4 Atari ST ("ICE!"): так сжаты файлы SNDH старых
// собраний. Поток читается с конца, вывод пишется с конца.

#include <cstdint>

namespace soundsinth::chiptune {

// Длина распакованного; 0 - не ICE или заголовок не сходится с длиной файла.
uint32_t ice_unpacked(const uint8_t* in, uint32_t size);
// Распаковывает в out ровно ice_unpacked() байт. false - поток битый.
bool ice_unpack(const uint8_t* in, uint32_t size, uint8_t* out);

} // namespace soundsinth::chiptune
