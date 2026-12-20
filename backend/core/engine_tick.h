// SPDX-License-Identifier: MIT
#pragma once

// Тик движка: 2.5 / tempo секунды (правило ProTracker), 2 * tempo / 5 тиков
// в секунду. Одна формула у секвенсора, загрузчика .mid и живого MIDI.

#include <cstdint>

#include "core/sample_rate.h"

namespace soundsinth {

// Длительность тика в отсчётах, дробь отбрасывается (как у OpenMPT,
// GetTickDuration Classic). tempo не ноль.
inline constexpr uint32_t engine_tick_samples(uint32_t tempo) {
    return (kSampleRateHz * 5u) / (tempo * 2u);
}

// Длительность тика в миллисекундах, с отбрасыванием.
inline constexpr uint32_t engine_tick_ms(uint32_t tempo) {
    return 2500u / tempo;
}

// Тиков в секунду с отбрасыванием: скорость вибрато и скольжения. Темп не
// ниже kMinTempo (32), тиков не меньше 12.
inline constexpr uint32_t engine_ticks_per_second(uint32_t tempo) {
    return 2u * tempo / 5u;
}

// Тиков в секунду с округлением: перевод огибающих и затухания из
// миллисекунд.
inline constexpr uint32_t engine_ticks_per_second_rounded(uint32_t tempo) {
    return (2u * tempo + 2u) / 5u;
}

// Миллисекунды в тики точной дробью, без округления частоты тиков. В 32
// битах: ms из uint16, темп до 255 - произведение меньше 2^25.
inline constexpr uint32_t ms_to_engine_ticks(uint32_t ms, uint32_t tempo) {
    return ms * 2u * tempo / 5000u;
}

} // namespace soundsinth
