// SPDX-License-Identifier: MIT
#pragma once

// Ricoh RF5C68 (FM Towns, System 18) и RF5C164 (Mega CD): восемь каналов PCM
// 8 разрядов (знак и величина) из своего ОЗУ 64 КБ, петля по метке 0xFF,
// огибающая и панорама. RF5C68 - как ядро MAME у VGMPlay (заливка ОЗУ
// блоком идёт постепенно, байт на отсчёт), RF5C164 - как ядро Gens; частота
// обоих - вход / 384. ОЗУ - снаружи.

#include <cstdint>

#include "core/chips/pcm_util.h"

namespace soundsinth::chips {

// Источник заливки ОЗУ: байт i данных.

class Rf5c68 {
public:
    void init(uint32_t clock);
    // ОЗУ 64 КБ, обнуляется.
    void attach(uint8_t* ram);
    void write(uint8_t reg, uint8_t data);
    // Байт ОЗУ в окне банка записи.
    void mem_write(uint32_t offset, uint8_t data);
    // Заливка ОЗУ с адреса start (в окне банка записи) из источника.
    void write_ram(uint32_t start, uint32_t length, RamSourceFn src, void* ctx);
    void next(int32_t& l, int32_t& r);
    uint32_t rate() const { return rate_; }
    uint32_t heard() const;

private:
    struct Channel {
        bool enable = false;
        uint8_t env = 0, pan = 0, start = 0;
        uint32_t addr = 0;
        uint16_t step = 0, loop = 0;
    };
    // Постепенная заливка: часть источника ещё не в ОЗУ.
    struct Stream {
        uint32_t base = 0, end = 0, cur = 0;
        RamSourceFn src = nullptr;
        void* ctx       = nullptr;
    };
    void copy(uint32_t n);
    void flush();
    void sample_check(uint32_t addr, uint16_t speed);

    static constexpr uint32_t kChannels = 8;
    Channel ch_[kChannels];
    Stream ms_;
    uint8_t* ram_  = nullptr;
    uint8_t cbank_ = 0;
    uint8_t wbank_ = 0;
    bool enable_   = false;
    uint32_t rate_ = 0;
};

class Rf5c164 {
public:
    // clock - вход; zero_patch - нулевой отсчёт звучит как -0x7F.
    void init(uint32_t clock, bool zero_patch);
    void attach(uint8_t* ram);
    void write(uint8_t reg, uint8_t data);
    void mem_write(uint32_t offset, uint8_t data);
    void write_ram(uint32_t start, uint32_t length, RamSourceFn src, void* ctx);
    void next(int32_t& l, int32_t& r);
    uint32_t rate() const { return rate_; }
    uint32_t heard() const;

private:
    struct Channel {
        bool enable  = false;
        uint32_t env = 0, pan = 0, mul_l = 0, mul_r = 0;
        uint32_t start = 0, addr = 0, loop = 0, step = 0, step_b = 0;
    };
    static constexpr uint32_t kChannels = 8;
    Channel ch_[kChannels];
    uint8_t* ram_    = nullptr;
    uint32_t cur_    = 0;
    uint32_t bank_   = 0;
    bool enable_     = false;
    bool zero_patch_ = false;
    float step_k_    = 0;
    uint32_t rate_   = 0;
};

} // namespace soundsinth::chips
