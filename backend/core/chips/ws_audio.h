// SPDX-License-Identifier: MIT
#pragma once

// Звук WonderSwan: четыре волновых канала (волна 32 отсчёта по 4 разряда из
// ОЗУ), PCM на втором (порт 0x89), свип третьего, шум на четвёртом.
// Поведение - как у ядра Oswan, которым играет VGMPlay: счёт сразу на
// частоте выхода.
//
// Порты 0x80-0x94 (журнал VGM пишет номер без 0x80), ОЗУ волн - 8 КБ (журнал
// за 0x1F40 не пишет).

#include <cstdint>

namespace soundsinth::chips {

class WsAudio {
public:
    static constexpr uint32_t kRam = 0x2000;

    void init(uint32_t clock, uint32_t rate);
    void write(uint8_t port, uint8_t value);
    void ram(uint32_t addr, uint8_t value) {
        if (addr < kRam) ram_[addr] = value;
    }
    void generate(int32_t* l, int32_t* r, uint32_t n);
    uint32_t heard() const;

private:
    struct Channel {
        uint32_t wave = 0;
        int32_t lvol = 0, rvol = 0;
        int32_t offset = 0, delta = 0, pos = 0;
    };
    int32_t delta_of(uint32_t reg) const;
    void sweep();

    static constexpr uint32_t kChannels = 4;
    Channel ch_[kChannels];
    int32_t sweep_delta_  = 0;
    int32_t sweep_offset_ = 0;
    int32_t sweep_time_   = 0;
    int32_t sweep_step_   = 0;
    int32_t sweep_count_  = 0;
    int32_t sweep_freq_   = 0;
    int32_t noise_type_   = 0;
    int32_t noise_rng_    = 1;
    int32_t pcm_l_        = 0;
    int32_t pcm_r_        = 0;
    uint8_t io_[0x100]    = {};
    uint8_t ram_[kRam]    = {};
    int32_t clock_        = 0;
    int32_t rate_         = 0;
};

} // namespace soundsinth::chips
