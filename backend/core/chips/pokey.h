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

namespace soundsinth::chips {

class Pokey {
public:
    void init();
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
    void fire(uint32_t ch);

    int32_t counter_[4]  = {};
    int32_t divisor_[4]  = {4, 4, 4, 4};
    uint32_t volume_[4]  = {};
    uint8_t output_[4]   = {};
    bool audible_[4]     = {};
    uint32_t polyadjust_ = 0;
    uint32_t p4_ = 0, p5_ = 0, p9_ = 0, p17_ = 0;
    uint32_t clockmult_ = 28;
    uint8_t audf_[4] = {}, audc_[4] = {};
    uint8_t audctl_ = 0;
    uint32_t sum_   = 0;
    // Шум poly17 по битам: 16 КБ в объекте (в арене трека), считает init().
    uint8_t p17_bits_[((1u << 17) - 1u + 7u) / 8u] = {};
};

} // namespace soundsinth::chips
