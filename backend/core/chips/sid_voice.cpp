// SPDX-License-Identifier: MIT
#include "core/chips/sid_voice.h"

#include "platform/compiler.h"
#include "platform/hot_path.h"

namespace soundsinth::chips {

namespace {

#include "core/chips/sid_waves.inc"

} // namespace

SOUNDSINTH_HOT_SWAP("sid")
SOUNDSINTH_NOINLINE uint32_t SidOsc::noise_bits(uint32_t n) {
    return (n >> 9 & 0x800u) | (n >> 8 & 0x400u) | (n >> 5 & 0x200u) | (n >> 3 & 0x100u) | (n >> 2 & 0x080u) | (n << 1 & 0x040u) | (n << 3 & 0x020u) |
           (n << 4 & 0x010u);
}

SOUNDSINTH_HOT_SWAP("sid")
void SidEnvelope::tick() {
    if (state_ != State::Attack && ++exp_ < exp_period_) return;
    exp_ = 0;
    if (hold_) return;
    if (state_ == State::Attack) {
        if (++level_ == 0xff) {
            state_  = State::Decay;
            period_ = kPeriods[ad_ & 15u];
        }
    } else if (level_ != sustain() || state_ == State::Release) {
        --level_;
    }
    // Делитель спада меняется только на этих уровнях, в любом состоянии.
    static constexpr uint8_t kBends[7][2] = {{0xff, 1}, {0x5d, 2}, {0x36, 4}, {0x1a, 8}, {0x0e, 16}, {0x06, 30}, {0x00, 1}};
    for (const auto& b : kBends) {
        if (level_ == b[0]) exp_period_ = b[1];
    }
    hold_ = level_ == 0;
}

// Место - свободное или то, к которому давно не обращались: занятое
// другим голосом сейчас же и понадобится.
SOUNDSINTH_COLD SOUNDSINTH_NOINLINE const uint8_t* SidMixes::make(uint8_t tag, uint32_t now, const int16_t (&dac)[2][64]) {
    constexpr int32_t kBusy = 20000; // тактов
    // Чипы файла считаются по очереди: такт обращения бывает впереди now.
    const auto age = [&](uint32_t i) { return static_cast<int32_t>(now - used_[i]); };
    uint32_t to    = 0;
    for (uint32_t i = 0; i < slots_; ++i) {
        if (tag_[i] == 0) {
            to = i;
            break;
        }
        if (age(i) > age(to)) to = i;
    }
    if (tag_[to] != 0 && age(to) < kBusy) return nullptr;
    const SidMixTable t = sid_mix_table(tag, (tag & 1u) != 0);
    uint8_t* const out  = table(to);
    if (levels(tag)) {
        auto* const to_level = reinterpret_cast<int16_t*>(out);
        for (uint32_t x = 0; x < kInputs; x += 2) {
            const uint32_t w = x & sid_mix(t, x);
            to_level[x / 2]  = static_cast<int16_t>(dac[0][w >> 6] + dac[1][w & 63u]);
        }
    } else {
        for (uint32_t x = 0; x < kInputs; ++x) {
            out[x] = static_cast<uint8_t>(sid_mix(t, x) >> 4);
        }
    }
    tag_[to]  = tag;
    used_[to] = now;
    return out;
}

SidMixTable sid_mix_table(uint8_t ctrl, bool old) {
    const uint32_t kind = ctrl >> 4 & 7u;
    return kSidWaves[old ? 0 : 1][kind == 5u ? 0 : kind == 3u ? 1 : kind == 6u ? 2 : 3]; // TP, TS, SP, TSP
}

uint32_t SidOsc::mixed(uint32_t ring, bool old) const {
    const uint32_t out = simple(ring);
    if ((ctrl & kSidNoise) != 0 || out == 0) return out;
    return out & sid_mix(sid_mix_table(ctrl, old), (ctrl & kSidSaw) != 0 ? acc >> 12 : out);
}

} // namespace soundsinth::chips
