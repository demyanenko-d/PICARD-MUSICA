// SPDX-License-Identifier: MIT
#pragma once

// Сжатие блоков Adlib Tracker II (A2M, A2T). Способ - по версии файла: 1 и 5 -
// sixpack (Хаффман с подстройкой и копии), 2 и 6 - LZW, 3 и 7 - LZSS, 4 и 8 -
// без сжатия, 9-11 - aPLib 0.26, 12-14 - LZH.

#include <cstdint>

namespace soundsinth::chiptune {

inline constexpr uint32_t kA2mUnpackWords = 0x4400; // рабочая память, слов

// Распаковывает bytes байт в out, не больше cap; остаток out не трогает.
// Возвращает длину распакованного; испорченный поток обрывается раньше.
uint32_t a2m_unpack(uint32_t version, const uint8_t* in, uint32_t bytes, uint8_t* out, uint32_t cap, uint32_t* work);

} // namespace soundsinth::chiptune
