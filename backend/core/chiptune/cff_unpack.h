// SPDX-License-Identifier: MIT
#pragma once

// Сжатие YsComp модулей BoomTracker 4 (CFF): LZW с растущей длиной кода и
// повторами, блоками.

#include <cstdint>

namespace soundsinth::chiptune {

inline constexpr uint32_t kCffPlainMax   = 0x10000;
inline constexpr uint32_t kCffDictionary = 0x8000;

// in - файл без заголовка, bytes - его длина; out - kCffPlainMax байт,
// dictionary - kCffDictionary слов. Длина распакованного, 0 - поток испорчен.
uint32_t cff_unpack(const uint8_t* in, uint32_t bytes, uint8_t* out, uint32_t* dictionary);

} // namespace soundsinth::chiptune
