// SPDX-License-Identifier: MIT
#pragma once

// Virtual Boy VSU: пять волновых каналов (волна 32 отсчёта по 6 разрядов),
// шум на шестом, огибающие, свип и модуляция частоты пятого канала.
// Поведение - как у ядра Mednafen, которым играет VGMPlay: частота вход /
// 120, на каждый отсчёт - счёт по тактам чипа.
//
// Адрес - как у журнала VGM (порт и регистр): адрес в чипе / 4.

#include <cstdint>

namespace soundsinth::chips {

class Vsu {
public:
    void init(uint32_t clock);
    void write(uint32_t addr, uint8_t v);
    void next(int32_t& l, int32_t& r);
    uint32_t rate() const { return rate_; }
    uint32_t heard() const;

private:
    void update(int32_t ts, int32_t& l, int32_t& r);
    void output(uint32_t ch, int32_t& l, int32_t& r) const;

    uint8_t intl_[6] = {}, left_[6] = {}, right_[6] = {};
    uint16_t freq_[6] = {}, env_ctl_[6] = {};
    uint8_t ram_addr_[6] = {};
    uint8_t sweep_ctl_   = 0;
    uint8_t wave_[5][32] = {};
    uint8_t mod_[32]     = {};
    int32_t eff_freq_[6] = {}, env_[6] = {}, wave_pos_[6] = {};
    int32_t mod_pos_      = 0;
    int32_t latch_div_[6] = {}, freq_cnt_[6] = {}, intl_cnt_[6] = {}, env_cnt_[6] = {};
    int32_t sweep_cnt_ = 0;
    int32_t fx_div_[6] = {}, intl_div_[6] = {}, env_div_[6] = {};
    int32_t sweep_div_    = 1;
    int32_t noise_div_    = 120;
    uint32_t noise_latch_ = 0, lfsr_ = 0;
    int32_t last_ts_ = 0;
    int32_t clock_ = 0, rate_ = 0, tm_smpl_ = 0, tm_clk_ = 0;
};

} // namespace soundsinth::chips
