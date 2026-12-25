// SPDX-License-Identifier: MIT
#pragma once

// Seta X1-010: 16 каналов - PCM 8 разрядов из ПЗУ или волна 128 байт из
// своей памяти с огибающей. Поведение - как у ядра MAME, которым играет
// VGMPlay: частота вход / 512.
//
// Память 0x2000: каналы по 8 байт в начале, волны 0x1000-0x1FFF, огибающие -
// по номеру с начала.

#include <cstdint>

#include "core/chips/pcm_util.h"

namespace soundsinth::chips {

class X1010 {
public:
    void init(uint32_t clock, RomRead rom);
    void write(uint32_t reg, uint8_t data);
    void next(int32_t& l, int32_t& r);
    uint32_t rate() const { return clock_ / 512u; }
    uint32_t heard() const;

private:
    // Шаги канала из регистров 0, 2, 3, 4 - на их записи, не на отсчёт.
    void update_steps(uint32_t ch);

    uint8_t reg_[0x2000]                = {};
    static constexpr uint32_t kChannels = 16;
    // Позиция Q14: у PCM область до 1 МБ, в 32 битах целой части 18 разрядов
    // (256 КБ) - длинный сэмпл перескакивал в начало (у VGMPlay так же).
    uint64_t smp_[kChannels]   = {};
    uint32_t env_[kChannels]   = {};
    uint32_t step_[kChannels]  = {};
    uint32_t estep_[kChannels] = {};
    uint32_t clock_            = 0;
    RomRead rom_;
};

} // namespace soundsinth::chips
