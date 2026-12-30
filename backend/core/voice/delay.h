// SPDX-License-Identifier: MIT
#pragma once

// Эхо: одна линия задержки, три отвода на выход (влево, вправо, в обе
// стороны) и отвод обратной связи со срезом верха. Моно вход, стерео выход,
// полная частота. Одно на движок, как ревербератор и хорус. Линия - в PSRAM:
// обращения к ней - пять последовательных потоков, кэшу XIP они не мешают.

#include <cstdint>

#include "core/model/delay_config.h"

namespace soundsinth::engine {

// Нулевая линия и Delay{} - тишина.
struct Delay {
    int16_t* line = nullptr; // model::kDelayLineLen отсчётов
    model::DelayConfig cfg;
    uint32_t pos    = 0;                    // куда пишется следующий отсчёт
    int32_t damp_q2 = 0;                    // память среза обратной связи
    uint32_t silent = model::kDelayLineLen; // сколько последних отсчётов линии - нули
};

// Обрабатывает блок: bus - моно вход (масштаб int16), отводы прибавляются к
// mix_l/mix_r в масштабе шины и, если задано, к шине ревербератора rev_bus
// (nullptr - ревербератора нет). Пустая линия без входа не считается.
void delay_process(Delay& d, const int32_t* bus, int32_t* mix_l, int32_t* mix_r, int32_t* rev_bus, uint32_t n_frames);

} // namespace soundsinth::engine
