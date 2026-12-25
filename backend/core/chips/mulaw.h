#pragma once

#include <cstdint>

namespace soundsinth::chips {

// mu-law C352 и ASIC 219 (MAME, "Verified from Wii Virtual Console Arcade"):
// шаг 1, 2, 4, 8, 16 по участкам, верхняя половина - отрицательные. Масштаб
// int16.
struct C352MuLaw {
    int16_t v[256] = {};
    constexpr C352MuLaw() {
        uint32_t j = 0;
        for (uint32_t i = 0; i < 128; i++) {
            v[i]  = static_cast<int16_t>(j << 5);
            j    += i < 16 ? 1u : i < 24 ? 2u : i < 48 ? 4u : i < 100 ? 8u : 16u;
        }
        for (uint32_t i = 128; i < 256; i++) {
            v[i] = static_cast<int16_t>(~static_cast<uint16_t>(v[i - 128]) & 0xffe0u);
        }
    }
};
inline constexpr C352MuLaw kC352MuLaw{};

// Сжатие C140 (MAME, libvgm; Starblade): 3 разряда порядка, 5 мантиссы и
// знак, ненормализованный нулевой участок. Масштаб int16.
struct C140MuLaw {
    int16_t v[256] = {};
    constexpr C140MuLaw() {
        for (uint32_t i = 0; i < 256; i++) {
            const uint32_t s1 = i & 7u;
            const int32_t m   = static_cast<int8_t>(i) >> 3;
            const uint32_t s2 = static_cast<uint32_t>(m < 0 ? -m : m) & 0x1fu;
            const int32_t x   = static_cast<int32_t>(((0x80u << s1) & 0xff00u) + (s2 << (s1 != 0 ? s1 + 3u : 4u)));
            v[i]              = static_cast<int16_t>((i & 0x80u) != 0 ? -x : x);
        }
    }
};
inline constexpr C140MuLaw kC140MuLaw{};

} // namespace soundsinth::chips
