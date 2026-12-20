// SPDX-License-Identifier: MIT
#pragma once

// Звук Game Boy (DMG, по разряду 31 частоты в VGM - CGB): два
// прямоугольника (первый со свипом), волна 32 отсчёта по 4 разряда, шум.
// Поведение - как у ядра MAME 2016, которым играет VGMPlay: счёт на частоте
// вход / 64, кадровый счётчик каждые 8192 такта, волна удвоена (настройка
// VGMPlay по умолчанию).
//
// Регистры - как их пишет журнал VGM: 0x00-0x16 - NR10-NR52, 0x20-0x2F -
// память волны.

#include <cstdint>

namespace soundsinth::chips {

class GbApu {
public:
    void init(uint32_t clock, bool cgb);
    void write(uint8_t reg, uint8_t data);
    // n отсчётов на частоте вход / 64, левая и правая стороны.
    void generate(int16_t* l, int16_t* r, uint32_t n);
    uint32_t heard() const;

private:
    struct Sound {
        uint8_t reg[5]       = {};
        bool on              = false;
        uint8_t channel      = 0;
        uint32_t length      = 0;
        uint32_t length_mask = 0x3f;
        bool length_counting = false, length_enabled = false;
        uint32_t cycles_left = 0;
        int32_t duty         = 0;
        bool env_enabled     = false;
        int32_t env_value = 0, env_dir = 0;
        uint32_t env_time = 0, env_count = 0;
        int32_t signal     = 0;
        uint32_t frequency = 0, freq_counter = 0;
        bool sweep_enabled = false, sweep_neg_used = false;
        uint32_t sweep_shift = 0;
        int32_t sweep_dir    = 1;
        uint32_t sweep_time = 0, sweep_count = 0;
        uint32_t level = 0, offset = 0, duty_count = 0;
        int32_t current     = 0;
        bool sample_reading = false;
        bool noise_short    = false;
        uint32_t lfsr       = 0;
    };

    void write_internal(uint8_t reg, uint8_t data);
    void power_off();
    void corrupt_wave();
    static void tick_length(Sound& s);
    int32_t next_sweep(Sound& s) const;
    void tick_sweep(Sound& s);
    static void tick_envelope(Sound& s);
    static bool dac(const Sound& s);
    // Частота канала: NRx3 и младшие 3 разряда NRx4.
    static uint32_t reg_frequency(const Sound& s) { return ((s.reg[4] & 7u) << 8) | s.reg[3]; }
    static void square(Sound& s, uint32_t cycles);
    void wave(Sound& s, uint32_t cycles);
    void noise(Sound& s, uint32_t cycles);
    void update(uint32_t cycles);
    uint32_t noise_period() const;

    Sound s1_, s2_, s3_, s4_;
    bool on_            = false;
    uint32_t vol_l_     = 0;
    uint32_t vol_r_     = 0;
    uint8_t route_      = 0; // NR51: разряды 0-3 правая, 4-7 левая
    uint32_t cycles_    = 0;
    uint8_t regs_[0x30] = {};
    uint32_t cnt_inc_   = 0;
    uint32_t cnt_val_   = 0;
    bool cgb_           = false;
};

} // namespace soundsinth::chips
