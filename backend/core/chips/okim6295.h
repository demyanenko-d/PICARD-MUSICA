// SPDX-License-Identifier: MIT
#pragma once

// OKI MSM6295: четыре голоса ADPCM 4 разряда из ПЗУ до 256 КБ (с банками
// NMK112 - больше), таблица из 128 сэмплов по 8 байт в начале ПЗУ.
// Поведение - как у ядра MAME, которым играет VGMPlay. Частота отсчётов -
// вход / 132 или / 165 (вывод 7).
//
// Регистры журнала VGM: 0x00 - команда, 0x08-0x0B - частота входа, 0x0C -
// вывод 7, 0x0E - режим NMK112, 0x0F - банк по 256 КБ, 0x10-0x13 - банки
// NMK112.

#include <cstdint>

#include "core/chips/pcm_util.h"

#include "core/chips/oki_adpcm.h"

namespace soundsinth::chips {

class Okim6295 {
public:
    // Байт ПЗУ по адресу; вне образа - ноль.

    // clock - вход, разряд 31 - вывод 7.
    void init(uint32_t clock, ReadFn read, void* ctx);
    void write(uint8_t reg, uint8_t data);
    // Отсчёт на частоте rate(): сумма голосов.
    int32_t next();
    uint32_t rate() const { return clock_ / (pin7_ ? 132u : 165u); }
    uint32_t heard() const;

private:
    struct Voice {
        bool playing  = false;
        uint32_t base = 0, sample = 0, count = 0;
        int32_t signal = -2, step = 0;
        int32_t volume = 0;
    };
    uint8_t rom(uint32_t offset) const;
    // Адрес из таблицы фраз: 18 разрядов из трёх байт с старшего.
    uint32_t rom24(uint32_t at) const {
        return ((static_cast<uint32_t>(rom(at)) << 16) | (static_cast<uint32_t>(rom(at + 1u)) << 8) | rom(at + 2u)) & 0x3ffffu;
    }
    void command(uint8_t data);

    // Таблицы чипа считает init(): они лежат в объекте, то есть в арене трека.
    int16_t diff_[kOkiDiffs] = {};
    Voice v_[4];
    int32_t command_     = -1;
    uint32_t bank_       = 0;
    uint8_t nmk_mode_    = 0;
    uint8_t nmk_bank_[4] = {};
    uint32_t clock_      = 0;
    bool pin7_           = false;
    ReadFn read_         = nullptr;
    void* ctx_           = nullptr;
};

} // namespace soundsinth::chips
