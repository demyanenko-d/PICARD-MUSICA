// SPDX-License-Identifier: MIT
#pragma once

// Звук WonderSwan: четыре волновых канала (волна 32 отсчёта по 4 разряда из
// ОЗУ), PCM на втором (порт 0x89), свип третьего, шум на четвёртом.
// Поведение - как у ядра Oswan, которым играет VGMPlay; отсчёт - как у
// чипа, раз в 128 тактов (24000 Гц), значением каналов в этот момент.
//
// Порты 0x80-0x94 (журнал VGM пишет номер без 0x80), ОЗУ волн - 8 КБ (журнал
// за 0x1F40 не пишет).

#include <cstdint>

namespace soundsinth::chips {

class WsAudio {
public:
    static constexpr uint32_t kRam = 0x2000;

    static constexpr uint32_t kSampleClocks = 128;

    void init(uint32_t clock);
    uint32_t rate() const { return clock_ / kSampleClocks; }
    void write(uint8_t port, uint8_t value); // port 0x80-0xFF: звуковые порты WonderSwan
    void ram(uint32_t addr, uint8_t value) {
        if (addr < kRam) ram_[addr] = value;
    }
    // Следующий отсчёт чипа, левая и правая стороны.
    void next(int32_t& l, int32_t& r);
    uint32_t heard() const;

private:
    struct Channel {
        uint32_t wave = 0;
        int32_t lvol = 0, rvol = 0;
        uint32_t period = 0; // тактов на отсчёт волны; 0 - стоит
        uint32_t clocks = 0; // тактов с последнего шага
        uint32_t pos    = 0;
    };
    static uint32_t period_of(uint32_t reg) { return reg == 0xffffu ? 0u : 2048u - (reg & 0x7ffu); }
    void sweep();

    static constexpr uint32_t kChannels = 4;
    Channel ch_[kChannels];
    uint32_t sweep_clocks_ = 0;
    int32_t sweep_time_    = 0;
    int32_t sweep_step_    = 0;
    int32_t sweep_count_   = 0;
    int32_t sweep_freq_    = 0;
    int32_t noise_type_    = 0;
    int32_t noise_rng_     = 0;
    int32_t pcm_l_         = 0;
    int32_t pcm_r_         = 0;
    uint8_t io_[0x80]      = {}; // порты 0x80-0xFF
    uint8_t& io(uint32_t port) { return io_[port & 0x7fu]; }
    uint8_t io(uint32_t port) const { return io_[port & 0x7fu]; }
    uint8_t ram_[kRam] = {};
    uint32_t clock_    = 0;
};

} // namespace soundsinth::chips
