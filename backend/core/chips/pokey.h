// SPDX-License-Identifier: MIT
#pragma once

// Atari POKEY: четыре канала с делителями (8 разрядов, попарно 16),
// шумы на poly4/5/9/17, фильтры верхних частот каналов 1 и 2 от 3 и 4,
// громкость 4 разряда и режим "только громкость". Поведение - как у ядра
// MAME 0.144, которым играет VGMPlay: счёт на частоте входа событиями
// каналов, выход - ступенчатая сумма каналов.
//
// Регистры 0x00-0x0F: AUDF1, AUDC1, ... AUDF4, AUDC4, AUDCTL, остальные на
// звук не влияют.

#include <cstdint>

#include "core/chips/pokey_regs.h"

namespace soundsinth::chips {

class Pokey {
public:
    static void fill_p17(uint8_t* bits); // kPokeyP17Bytes байт
    // p17 - таблица fill_p17, живёт дольше чипа.
    void init(const uint8_t* p17);
    // Порог неслышного чистого тона: делитель меньше clock / 44100 - тон выше
    // половины частоты вывода (задумка MAME, pokey.c "50% duty cycle").
    void set_ultrasonic(uint32_t divisor) { ultra_ = divisor; }
    void write(uint8_t reg, uint8_t data);
    // Начало такта: каналы с нулевым счётчиком переключаются; возвращает
    // тактов до следующего события (от 1 до 2^14).
    uint32_t start();
    // ticks тактов (не больше start()) с текущей суммой. Счётчик, дошедший
    // до нуля, переключится в start() - после записей этой границы, как у
    // VGMPlay.
    void advance(uint32_t ticks);
    // Сумма каналов сейчас.
    int32_t level() const { return static_cast<int32_t>(sum_); }
    uint32_t heard() const;

private:
    static constexpr uint32_t kChannels = kPokeyChannels;

    void fire(uint32_t ch);

    int32_t counter_[kChannels] = {};
    int32_t divisor_[kChannels] = {4, 4, 4, 4};
    uint32_t volume_[kChannels] = {};
    uint8_t output_[kChannels]  = {};
    bool audible_[kChannels]    = {};
    uint32_t polyadjust_        = 0;
    uint32_t p4_                = 0;
    uint32_t p5_                = 0;
    uint32_t p9_                = 0;
    uint32_t p17_               = 0;
    uint32_t clockmult_         = kClocks64kHz;
    uint32_t ultra_             = 0;
    uint8_t audf_[kChannels]    = {};
    uint8_t audc_[kChannels]    = {};
    uint8_t audctl_             = 0;
    uint32_t sum_               = 0;
    const uint8_t* p17_bits_    = nullptr;
};

} // namespace soundsinth::chips
