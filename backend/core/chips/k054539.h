// SPDX-License-Identifier: MIT
#pragma once

// Konami K054539: восемь каналов PCM из ПЗУ - 8 и 16 разрядов, DPCM 4
// разряда, ход назад, петля по метке конца, громкость, панорама и посыл в
// реверберацию (кольцо 8192 отсчётов). Поведение - как у ядра MAME, которым
// играет VGMPlay: частота вход / 384 (clock меньше 1 МГц - уже частота отсчётов).
//
// Регистры 0x000-0x22F: 0x20 байт на канал (шаг, громкость, реверберация,
// панорама, петля, начало), 0x200 - вид и петля, 0x214/0x215 - ключи,
// 0x22D/0x22E - порт памяти, 0x22F - общее управление.

#include <cstdint>

#include "core/chips/pcm_util.h"

namespace soundsinth::chips {

// Вход чипа по частоте из заголовка VGM: ниже 1 МГц - это частота отсчётов,
// вход - в 384 раза выше.
inline uint32_t k054539_input_clock(uint32_t clock) {
    return clock < 1000000u ? clock * 384u : clock;
}

class K054539 {
public:
    // flags - байт 0x95 заголовка VGM: разряд 1 - без реверберации, 2 -
    // начало запоминается до нажатия.
    void init(uint32_t clock, uint8_t flags, RomRead rom);
    void write(uint32_t reg, uint8_t data);
    // n отсчётов на частоте rate(), левая и правая стороны (половина шкалы).
    void generate(int16_t* l, int16_t* r, uint32_t n);
    uint32_t rate() const { return clock_ / 384u; }
    uint32_t heard() const;

private:
    struct Mix {
        float l, r, reverb;
    };
    Mix mix_of(const uint8_t* b1) const;
    static constexpr uint32_t kChannels = 8;

    struct Channel {
        uint32_t pos = 0, pfrac = 0;
        int32_t val = 0, pval = 0;
    };
    void make_tables();
    uint8_t rom(uint32_t addr) const { return rom_(addr); }
    bool reg_update() const { return (regs_[0x22f] & 0x80u) == 0; }

    // Таблицы чипа считает init(): они лежат в объекте, то есть в арене трека.
    float vol_[256]              = {};
    float pan_[15]               = {};
    uint8_t regs_[0x230]         = {};
    uint8_t latch_[kChannels][3] = {};
    int16_t reverb_[0x2000]      = {};
    uint32_t reverb_pos_         = 0;
    uint32_t cur_ptr_            = 0;
    Channel ch_[kChannels];
    uint32_t clock_ = 0;
    uint8_t flags_  = 0;
    RomRead rom_;
};

} // namespace soundsinth::chips
