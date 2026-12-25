// SPDX-License-Identifier: MIT
#pragma once

// Звук HuC6280 (PC Engine): шесть каналов с волной 32 отсчёта по 5 разрядов,
// режим DDA (прямой ЦАП), шум на каналах 5-6, LFO канала 2 над каналом 1,
// громкость канала - по 1.06 дБ на шаг, стороны и общая - по 2.1 дБ.
// Поведение - как у ядра Ootake, которым играет VGMPlay. Выход - на частоте
// выхода, шаги волны и шума - ступеньками BLEP.
//
// Регистры 0-9: 0 - выбор канала, 1 - общая громкость сторон, 2-3 -
// частота, 4 - включение, DDA и громкость, 5 - стороны канала, 6 - волна
// или DDA, 7 - шум, 8 - частота LFO, 9 - управление LFO.

#include <cstdint>

#include "core/chips/blep.h"

namespace soundsinth::chips {

class Huc6280 {
public:
    static constexpr uint32_t kMaxBatch = 64;
    using Row                           = BlepMix<2, kMaxBatch>::Row;

    // clock - вход PSG, Гц; rate - частота выхода; honey - поправка
    // "Honey in the Sky" (разряд 31 частоты в VGM).
    void init(uint32_t clock, uint32_t rate, bool honey);
    void write(uint8_t reg, uint8_t data);
    // n отсчётов выхода с усилением gain добавляются к l и r; rows - две
    // строки разностей на время вызова.
    void render(Row* rows, int32_t* l, int32_t* r, int32_t gain, uint32_t n);
    uint32_t heard() const;

private:
    struct Channel {
        uint32_t frq = 0;
        bool on = false, dda = false, noise_on = false;
        uint32_t volume = 0, volume_l = 0, volume_r = 0;
        int32_t out_l = 0, out_r = 0;
        int8_t wave[32]     = {}; // 5 разрядов: от -14 до 17
        uint32_t wave_index = 0;
        int32_t dda_sample  = 0;
        uint32_t phase = 0, delta = 0;
        uint32_t noise_frq = 0, noise_delta = 0;
        int32_t last_l = 0, last_r = 0; // уровень в строках разностей
    };
    static constexpr uint32_t kChannels = 6;

    void levels(Channel& c) const;
    uint32_t delta_of(uint32_t frq) const;
    // Канал звучит: включён и не занят под LFO.
    bool sounds(uint32_t i) const { return ch_[i].on && (i != 1 || lfo_ctrl_ == 0); }
    // Уровень канала i на стороны с отсчёта idx и фазы phase.
    void put(uint32_t i, uint32_t idx, uint32_t phase);
    void advance(uint32_t i, uint32_t n);
    void advance_lfo(uint32_t n);

    Channel ch_[kChannels];
    int32_t fade_l_[kChannels] = {};
    int32_t fade_r_[kChannels] = {};
    uint32_t sel_              = 0;
    uint32_t main_l_           = 0;
    uint32_t main_r_           = 0;
    uint32_t lfo_frq_          = 0;
    uint32_t lfo_ctrl_         = 0;
    bool wave_crash_           = false;
    bool honey_                = false;
    double resample_           = 0; // вход / частота выхода
    // Шаги фаз под LFO и частоты, по которым они посчитаны; 0 - не считались.
    int32_t lfo_f0_     = 0;
    uint32_t lfo_f1_    = 0;
    uint32_t lfo_step0_ = 0;
    uint32_t lfo_step1_ = 0;
    // Биты шума, 4 КБ: в объекте (в арене трека), считает init().
    uint8_t noise_[4096] = {};
    BlepMix<2, kMaxBatch> out_;
};

} // namespace soundsinth::chips
