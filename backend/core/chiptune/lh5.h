// SPDX-License-Identifier: MIT
#pragma once

// Распаковка сырого потока LHA -lh5- (YM в архиве LHA, VTX): окно 8 КБ,
// блоки по три дерева Хаффмана. Поведение - как у lhasa в ZXTune: биты со
// старшего, история до начала вывода - пробелы, нехватка входа - конец.

#include <cstdint>

namespace soundsinth::chiptune {

// Таблицы деревьев: на время распаковки, место даёт вызывающий.
struct Lh5Work {
    static constexpr uint32_t kCodes   = 510;
    static constexpr uint32_t kTemp    = 19;
    static constexpr uint32_t kOffsets = 14;
    static constexpr uint32_t kMaxBits = 24;
    struct Tree {
        uint16_t count[kMaxBits + 1];
        uint16_t symbol[kCodes];
        int16_t single; // >= 0 - дерево из одного символа, бит не читает
    };
    Tree code, aux; // aux - вспомогательное дерево, затем дерево позиции
    uint8_t len[kCodes];
};

// Распаковывает in[0..size) в out не больше cap байт; число байт вывода.
// Вход кончился раньше - выведенное до того; испорченное дерево - 0.
uint32_t lh5_unpack(const uint8_t* in, uint32_t size, uint8_t* out, uint32_t cap, Lh5Work& work);

} // namespace soundsinth::chiptune
