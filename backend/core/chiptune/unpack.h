// SPDX-License-Identifier: MIT
#pragma once

// Распаковщики данных ZX Spectrum, в которых лежат модули внутри файлов.
//
// Hrust 1 (Дмитрий Пьянков, 1997-1999): блок с заголовком "HR", длина
// распакованного (2), длина блока (2), шесть последних байт распакованного
// как есть; дальше поток - 16-битные слова битов (младший байт первым, биты
// от старшего) вперемешку с байтами данных.
//
// MicroSpace Packer: заголовок "MsPk" и адреса блока, тот же поток битов,
// пять последних байт как есть.
//
// ASC LZS Pack: самораспаковка, блок узнаётся по коду распаковщика; поток
// байтов - литералы, заполнение одним байтом и копии назад.
//
// Распакованное - до 0xC000 байт; у MicroSpace и LZS последняя копия
// может выйти за предел, у Hrust 1 такой блок бракуется.

#include <cstdint>

namespace soundsinth::chiptune {

inline constexpr uint32_t kUnpackLimit = 0xC000;
inline constexpr uint32_t kUnpackMax   = kUnpackLimit + 0x100; // буфер out

// Блок, упакованный одним из упаковщиков, с начала p (avail байт до конца
// данных) - в out (kUnpackMax байт). Возвращает длину распакованного; 0 -
// блока с p нет или поток испорчен. name - упаковщик.
uint32_t unpack(const uint8_t* p, uint32_t avail, uint8_t* out, const char** name);

} // namespace soundsinth::chiptune
