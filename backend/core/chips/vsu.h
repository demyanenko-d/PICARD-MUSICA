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
    void write(uint32_t addr, uint8_t data);
    void next(int32_t& l, int32_t& r);
    uint32_t rate() const { return rate_; }
    uint32_t heard() const;

private:
    static constexpr uint32_t kChannels     = 6;
    static constexpr uint32_t kSweepChannel = 4; // свип и модуляция частоты
    static constexpr uint32_t kNoiseChannel = 5;
    // Делители в тактах чипа: отсчёт выхода и защёлка шума, шаг эффектов,
    // интервал и огибающая - в шагах эффектов.
    static constexpr int32_t kLatchPeriod = 120;
    static constexpr int32_t kFxPeriod    = 4800;
    static constexpr int32_t kIntervalDiv = 4;
    static constexpr int32_t kEnvDiv      = 4;
    // Регистр интервала канала: разряд 7 - канал звучит, разряд 5 - стоп по
    // счёту интервала.
    static constexpr uint8_t kIntlOn       = 0x80u;
    static constexpr uint8_t kIntlAutoStop = 0x20u;

    void reset_dividers(uint32_t ch);
    void update(int32_t ts, int32_t& l, int32_t& r);
    void clock_wave(uint32_t ch, int32_t chunk);
    void clock_envelope(uint32_t ch);
    void clock_sweep_mod();
    void output(uint32_t ch, int32_t& l, int32_t& r) const;

    uint8_t intl_[kChannels]     = {};
    uint8_t left_[kChannels]     = {};
    uint8_t right_[kChannels]    = {};
    uint16_t freq_[kChannels]    = {};
    uint16_t env_ctl_[kChannels] = {};
    uint8_t ram_addr_[kChannels] = {};
    uint8_t sweep_ctl_           = 0;
    uint8_t wave_[5][32]         = {};
    uint8_t mod_[32]             = {};
    int32_t eff_freq_[kChannels] = {};
    int32_t env_[kChannels]      = {};
    int32_t wave_pos_[kChannels] = {};
    int32_t mod_pos_             = 0;
    // Как у железа (libvgm): начальное значение огибающей для повтора;
    // EnvelopeModMask (1 - неповторная дошла до конца, 2 - и после этого
    // записан SxEV0: заперта до SxINT); ModState (после 32 шагов неповторная
    // модуляция и свип стоят); ModLock - запись S5FQL (1) или S5FQH (2)
    // защёлкивает байт до любой другой записи в чип.
    uint8_t env_reload_[kChannels] = {};
    uint8_t env_mask_[kChannels]   = {};
    uint8_t mod_state_             = 0;
    uint8_t mod_lock_              = 0;
    int32_t latch_div_[kChannels]  = {};
    int32_t freq_cnt_[kChannels]   = {};
    int32_t intl_cnt_[kChannels]   = {};
    int32_t env_cnt_[kChannels]    = {};
    int32_t sweep_cnt_             = 0;
    int32_t fx_div_[kChannels]     = {};
    int32_t intl_div_[kChannels]   = {};
    int32_t env_div_[kChannels]    = {};
    int32_t sweep_div_             = 1;
    int32_t noise_div_             = kLatchPeriod;
    uint32_t noise_latch_          = 0;
    uint32_t lfsr_                 = 0;
    int32_t last_ts_               = 0;
    int32_t clock_                 = 0;
    int32_t rate_                  = 0;
    // Такт чипа текущего отсчёта: floor(отсчёт * clock_ / rate_) по шагам -
    // целая часть ts_step_ и остаток ts_rem_ в ts_frac_.
    int32_t ts_      = 0;
    int32_t ts_frac_ = 0;
    int32_t ts_step_ = 0;
    int32_t ts_rem_  = 0;
};

} // namespace soundsinth::chips
