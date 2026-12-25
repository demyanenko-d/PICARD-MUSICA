// SPDX-License-Identifier: MIT
#pragma once

// OKI MSM6258 (X68000): один голос ADPCM 4 разряда из байтов, которые
// приходят в регистр данных (обычно потоком журнала), очередь на 64 байта
// (у чипа её нет: байт подаёт DMA по запросу), затухание при опустошении, панорама выключением сторон. Поведение - как у
// ядра MAME, которым играет VGMPlay: выход 12 разрядов, сдвинутый на 4.
//
// Регистры журнала VGM: 0x00 - управление (стоп, игра), 0x01 - данные,
// 0x02 - панорама, 0x08-0x0B - частота входа, 0x0C - делитель.

#include <cstdint>

#include "core/chips/oki_adpcm.h"

namespace soundsinth::chips {

class Okim6258 {
public:
    // clock - вход, divider - номер делителя (1024, 768, 512, 512).
    void init(uint32_t clock, uint8_t divider);
    void write(uint8_t reg, uint8_t data);
    // Отсчёт на частоте rate(), левая и правая стороны.
    void next(int32_t& l, int32_t& r);
    // Выбросить очередь: принятый байт доигрывает.
    void flush() {
        rd_ = wr_;
        if (empty_ == 0) empty_ = 1;
    }
    uint32_t rate() const { return (clock_ + divider_ / 2u) / divider_; }
    uint32_t heard() const { return playing_ && empty_ < 2 ? 1u : 0u; }

private:
    int32_t adpcm(uint32_t nibble);

    // Таблицы чипа считает init(): они лежат в объекте, то есть в арене трека.
    int16_t diff_[kOkiDiffs] = {};
    bool playing_            = false;
    uint32_t clock_          = 0;
    uint32_t divider_        = 1024;
    uint8_t clock_buf_[4]    = {};
    uint8_t data_in_         = 0;
    uint32_t shift_          = 0;
    // Очередь байтов: чтение и запись по кругу.
    static constexpr uint32_t kQueue     = 64;
    static constexpr uint32_t kQueueMask = kQueue - 1;
    uint8_t buf_[kQueue]                 = {};
    uint8_t rd_                          = 0;
    uint8_t wr_                          = 0;
    // Сколько полубайтов подряд очередь пуста (2 и больше - выход затухает),
    // до 0x80; 0xff - очередь ещё не заводилась.
    uint8_t empty_  = 0xff;
    uint8_t pan_    = 0;
    int32_t last_   = 0;
    int32_t signal_ = -2;
    int32_t step_   = 0;
};

} // namespace soundsinth::chips
