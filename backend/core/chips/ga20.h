// SPDX-License-Identifier: MIT
#pragma once

// Irem GA20: четыре канала PCM 8 разрядов без знака из ПЗУ, громкость по
// гиперболе. Поведение - как у ядра MAME, которым играет VGMPlay: частота
// вход / 4, моно.

#include <cstdint>

namespace soundsinth::chips {

class Ga20 {
public:
    using ReadFn = uint8_t (*)(void* ctx, uint32_t addr);

    void init(ReadFn read, void* ctx);
    void write(uint8_t reg, uint8_t data);
    // n отсчётов на частоте вход / 4 (половина шкалы).
    void generate(int16_t* out, uint32_t n);
    uint32_t heard() const;

private:
    struct Channel {
        uint32_t rate = 0, start = 0, pos = 0, frac = 0, end = 0, volume = 0;
        bool play = false;
    };
    Channel ch_[4];
    ReadFn read_ = nullptr;
    void* ctx_   = nullptr;
};

} // namespace soundsinth::chips
