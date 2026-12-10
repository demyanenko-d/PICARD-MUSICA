// SPDX-License-Identifier: MIT
#include "core/chips/ga20.h"

namespace soundsinth::chips {

void Ga20::init(ReadFn read, void* ctx) {
    *this = Ga20{};
    read_ = read;
    ctx_  = ctx;
}

void Ga20::generate(int16_t* out, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        int32_t s = 0;
        for (Channel& c : ch_) {
            if (!c.play) continue;
            s      += (static_cast<int32_t>(read_(ctx_, c.pos)) - 0x80) * static_cast<int32_t>(c.volume);
            c.frac += c.rate;
            c.pos  += c.frac >> 24;
            c.frac &= 0xffffffu;
            c.play  = c.pos < c.end - 0x20u;
        }
        // Четверть суммы, как у MAME, и ещё половина - запас шкалы.
        out[i] = static_cast<int16_t>((s >> 2) / 2);
    }
}

void Ga20::write(uint8_t reg, uint8_t data) {
    Channel& c = ch_[(reg >> 3) & 3u];
    switch (reg & 7u) {
        case 0:
            c.start = (c.start & 0xff000u) | (static_cast<uint32_t>(data) << 4);
            break;
        case 1:
            c.start = (c.start & 0x00ff0u) | (static_cast<uint32_t>(data) << 12);
            break;
        case 2:
            c.end = (c.end & 0xff000u) | (static_cast<uint32_t>(data) << 4);
            break;
        case 3:
            c.end = (c.end & 0x00ff0u) | (static_cast<uint32_t>(data) << 12);
            break;
        case 4:
            c.rate = 0x1000000u / (256u - data);
            break;
        case 5:
            c.volume = (data * 256u) / (data + 10u);
            break;
        case 6:
            c.play = data != 0;
            c.pos  = c.start;
            c.frac = 0;
            break;
        default:
            break;
    }
}

uint32_t Ga20::heard() const {
    uint32_t n = 0;
    for (const Channel& c : ch_) {
        n += c.play && c.volume != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
