// SPDX-License-Identifier: MIT
#pragma once

// OPL2 (YM3812, YM3526) и OPL3 (YMF262) на движке OPL3, на частоте чипа:
// отсчёт выхода - среднее отсчётов чипа (Box). На сетке выхода модулятор с
// сильной обратной связью (почти шум) доходил до несущей интерполяцией -
// хрип вместо тона.

#include <cstdint>

#include "platform/compiler.h"

#include "core/chips/fm_box.h"

namespace soundsinth::chips {

struct Opl3Chip {
    static constexpr uint32_t kChannels = Opl3Engine::CHANNELS;
    // Буферы каналов на время run: общие у чипов одного плеера.
    using Rows = int16_t[kChannels][kFmBatch];

    Fm<Opl3Engine> fm;
    const bool opl3;
    const uint32_t channels;
    Box<2> box;            // стороны L и R на частоте чипа
    bool wave     = false; // OPL2: формы волны разрешены регистром 1
    bool bank2    = false; // OPL3: разряд NEW, второй банк открыт
    uint32_t live = 0;     // каналов звучало в последнем куске run

    explicit Opl3Chip(bool is_opl3);
    // n отсчётов в сумму l и r с весом gain; rate - box_rate(частота, делитель).
    // Не встраивается: один на OPL и Y8950.
    SOUNDSINTH_NOINLINE void run(const BoxRate& rate, Rows& rows, int32_t gain, int32_t* l, int32_t* r, uint32_t n);
    static uint32_t divider(bool is_opl3) { return is_opl3 ? 288u : 72u; }
};

} // namespace soundsinth::chips
