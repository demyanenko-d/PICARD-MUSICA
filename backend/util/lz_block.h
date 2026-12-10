// SPDX-License-Identifier: MIT
#pragma once

// Сжатие блока простым LZ77 в формате блока LZ4: последовательности
// "литералы, ссылка назад". Ссылки - только внутри блока, поэтому каждый
// блок распаковывается сам по себе. Блок не длиннее 65535 байт: смещение - 16 бит.
//
// Последовательность: байт-токен (старшая тетрада - число литералов,
// младшая - длина ссылки минус 4; 15 - продолжение байтами по 255 и
// остатку), литералы, смещение ссылки двумя байтами младшим вперёд.
// Последняя последовательность - одни литералы: на них вход кончается.

#include <cstdint>

namespace util {

inline constexpr uint32_t kLzHashBits    = 13;
inline constexpr uint32_t kLzHashEntries = 1u << kLzHashBits;
inline constexpr uint32_t kLzBlockMax    = 0xffffu;

// Худший случай сжатого: литералы целиком и байты длины.
constexpr uint32_t lz_bound(uint32_t n) {
    return n + n / 255u + 16u;
}

// Сжать src[0..n) в dst ёмкостью cap. hash - kLzHashEntries слов, их
// содержимое не важно. Возврат - длина сжатого, 0 - не влезло или n больше
// kLzBlockMax.
uint32_t lz_compress(const uint8_t* src, uint32_t n, uint8_t* dst, uint32_t cap, uint16_t* hash);

// Распаковать src[0..n) в dst ёмкостью cap. Возврат - длина распакованного,
// 0 - вход испорчен или не влез.
uint32_t lz_decompress(const uint8_t* src, uint32_t n, uint8_t* dst, uint32_t cap);

} // namespace util
