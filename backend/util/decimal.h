// SPDX-License-Identifier: MIT
#pragma once

// Число десятичными цифрами для имён и путей.

#include <cstdint>

namespace util {

// v цифрами в out (без нуля на конце), не больше max цифр: старшие сверх
// max отбрасываются. Возврат - число цифр.
inline uint32_t put_dec(char* out, uint32_t v, uint32_t max = 10) {
    char d[10];
    uint32_t k = 0;
    do {
        d[k++]  = static_cast<char>('0' + v % 10u);
        v      /= 10u;
    } while (v != 0u && k < max && k < sizeof(d));
    for (uint32_t i = 0; i < k; ++i) {
        out[i] = d[k - 1u - i];
    }
    return k;
}

} // namespace util
