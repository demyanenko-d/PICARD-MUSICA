// SPDX-License-Identifier: MIT
#pragma once

// Irem GA20: четыре канала PCM 8 разрядов без знака из ПЗУ, громкость по
// гиперболе. Поведение - как у MAME 0.203+ и libvgm: частота вход / 4, моно,
// конец сэмпла - байт 0x00 (регистры 2-3, второй адрес, не читаются).

#include <cstdint>

#include "core/chips/pcm_util.h"

namespace soundsinth::chips {

class Ga20 {
public:
    void init(RomRead rom);
    void write(uint8_t reg, uint8_t data);
    // n отсчётов на частоте вход / 4 (половина шкалы).
    void generate(int16_t* out, uint32_t n);
    uint32_t heard() const;

private:
    struct Channel {
        uint32_t rate = 0, start = 0, pos = 0, frac = 0, volume = 0;
        bool play = false;
    };
    Channel ch_[4];
    RomRead rom_;
};

} // namespace soundsinth::chips
