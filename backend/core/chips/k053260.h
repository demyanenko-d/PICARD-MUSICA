// SPDX-License-Identifier: MIT
#pragma once

// Konami K053260: четыре канала PCM 8 разрядов или упакованный DPCM 4
// разряда из ПЗУ, петля, громкость и панорама. Поведение - как у ядра MAME,
// которым играет VGMPlay: частота вход / 32; стороны переставлены, как у
// VGMPlay.

#include <cstdint>

namespace soundsinth::chips {

class K053260 {
public:
    using ReadFn = uint8_t (*)(void* ctx, uint32_t addr);
    using SizeFn = uint32_t (*)(void* ctx);

    void init(uint32_t clock, ReadFn read, SizeFn size, void* ctx);
    void write(uint8_t reg, uint8_t data);
    // n отсчётов на частоте вход / 32 (половина шкалы).
    void generate(int16_t* l, int16_t* r, uint32_t n);
    uint32_t heard() const;

private:
    struct Channel {
        uint32_t rate = 0, delta = 1, size = 0, start = 0, bank = 0, volume = 0, pan = 0, pos = 0;
        bool play = false, loop = false, ppcm = false;
        int8_t ppcm_data = 0;
    };
    uint32_t delta_of(uint32_t rate) const;

    Channel ch_[4];
    uint8_t regs_[0x30] = {};
    uint32_t mode_ = 0, clock_ = 0;
    ReadFn read_ = nullptr;
    SizeFn size_ = nullptr;
    void* ctx_   = nullptr;
};

} // namespace soundsinth::chips
