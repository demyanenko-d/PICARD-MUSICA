// SPDX-License-Identifier: MIT
#pragma once

// Приёмник команд журнала VGM от эмуляторов KSS, SAP и SNDH.

#include <cstdint>

#include "core/vgm/vgm_format.h"

namespace soundsinth::chiptune {

// Команда журнала VGM: отсчёт 44100 Гц от начала кадра или периода, байты
// команды.
struct CmdSink {
    void* self;
    void (*write)(void* self, uint32_t sample, const uint8_t* bytes, uint32_t n);
};

// Отсчётов журнала в периоде [base, base + period) тактов машины с частотой
// clock; отсчёт периода - округлением вниз от начала трека, без накопления.
inline uint32_t period_samples(uint64_t base, uint32_t period, uint32_t clock) {
    return static_cast<uint32_t>((base + period) * vgm::fmt::kLogRate / clock - base * vgm::fmt::kLogRate / clock);
}

// Отсчёт журнала такта now (от начала трека) внутри периода: s0 - отсчёт
// начала периода (base * kLogRate / clock), lim - отсчётов в периоде
// (period_samples); оба - раз на период. Не дальше последнего отсчёта.
inline uint32_t sample_in_period(uint64_t now, uint32_t clock, uint64_t s0, uint32_t lim) {
    const auto at = static_cast<uint32_t>(now * vgm::fmt::kLogRate / clock - s0);
    return at < lim ? at : lim - 1u;
}

} // namespace soundsinth::chiptune
