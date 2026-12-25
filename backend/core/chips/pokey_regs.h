// SPDX-License-Identifier: MIT
#pragma once

// Регистры POKEY и делитель канала: общее у Pokey (модель ASAP) и PokeyHw.

#include <cstdint>

namespace soundsinth::chips {

inline constexpr uint32_t kPokeyChannels = 4;
// Шум poly17 по битам, 16 КБ: одна таблица на все чипы вида у плеера.
inline constexpr uint32_t kPokeyP17Bytes = ((1u << 17) - 1u + 7u) / 8u;

// AUDC канала: шум (разряды 5-7) и громкость (0-3).
inline constexpr uint8_t kAudcNotPoly5   = 0x80;
inline constexpr uint8_t kAudcPoly4      = 0x40;
inline constexpr uint8_t kAudcPure       = 0x20;
inline constexpr uint8_t kAudcVolumeOnly = 0x10;
// AUDCTL: полином, частоты каналов, пары, фильтры, база 15 кГц.
inline constexpr uint8_t kAudctlPoly9      = 0x80;
inline constexpr uint8_t kAudctlCh1HiClk   = 0x40;
inline constexpr uint8_t kAudctlCh3HiClk   = 0x20;
inline constexpr uint8_t kAudctlCh12Joined = 0x10;
inline constexpr uint8_t kAudctlCh34Joined = 0x08;
inline constexpr uint8_t kAudctlCh1Filter  = 0x04;
inline constexpr uint8_t kAudctlCh2Filter  = 0x02;
inline constexpr uint8_t kAudctl15kHz      = 0x01;

// Тактов на шаг одного куска счёта.
inline constexpr uint32_t kPokeyMaxTicks = 1u << 14;
// Тактов 1.79 МГц на шаг базы 15 и 64 кГц.
inline constexpr uint32_t kClocks15kHz = 114;
inline constexpr uint32_t kClocks64kHz = 28;

inline uint32_t pokey_base_clocks(uint8_t audctl) {
    return (audctl & kAudctl15kHz) != 0 ? kClocks15kHz : kClocks64kHz;
}

// Делитель канала ch: на базе 64/15 кГц - (AUDF + 1) * mult, на 1.79 МГц -
// AUDF + 4, пара на 1.79 МГц - 16 разрядов + 7.
inline uint32_t pokey_divisor(uint32_t ch, uint8_t audctl, const uint8_t (&audf)[kPokeyChannels], uint32_t mult) {
    const bool odd   = (ch & 1u) != 0;
    const bool hi    = (audctl & (ch < 2 ? kAudctlCh1HiClk : kAudctlCh3HiClk)) != 0;
    const bool pair  = odd && (audctl & (ch == 1 ? kAudctlCh12Joined : kAudctlCh34Joined)) != 0;
    const uint32_t f = pair ? audf[ch] * 256u + audf[ch - 1] : audf[ch];
    if (pair) return hi ? f + 7u : (f + 1u) * mult;
    if (!odd && hi) return f + 4u;
    return (f + 1u) * mult;
}

// Выход канала ch идёт через фильтр верхних частот (каналы 1 и 2): у такого
// канала и ультразвуковой тон слышен - фильтр, защёлкиваемый каналом 3 или 4,
// делает из него звук ("пила" Altirra).
inline bool pokey_filtered(uint32_t ch, uint8_t audctl) {
    return (ch == 0 && (audctl & kAudctlCh1Filter) != 0) || (ch == 1 && (audctl & kAudctlCh2Filter) != 0);
}

// Тик канала ch защёлкивает фильтр верхних частот (каналы 3 и 4).
inline bool pokey_clocks_filter(uint32_t ch, uint8_t audctl) {
    return (ch == 2 && (audctl & kAudctlCh1Filter) != 0) || (ch == 3 && (audctl & kAudctlCh2Filter) != 0);
}

} // namespace soundsinth::chips
