// SPDX-License-Identifier: MIT
#include "core/vgm/vgm_unit.h"

namespace soundsinth::vgm {

const uint8_t* g_rhythm_rom = nullptr;

SOUNDSINTH_NOINLINE void set_span(Unit& u, uint32_t divider) {
    const uint64_t span = (static_cast<uint64_t>(u.spec.clock) << 16) / (static_cast<uint64_t>(divider) * kRate);
    u.span              = span > ((kBatch - 2u) << 16) ? (kBatch - 2u) << 16 : (span != 0 ? static_cast<uint32_t>(span) : 1u);
    u.recip             = (uint64_t{1} << 43) / u.span;
}

void ay_end(AyChip& chip, Unit& u, int32_t gain, uint32_t n) {
    int16_t* out[AyChip::kChannels];
    rows(out, u.sc->psg.out, AyChip::kChannels);
    if (!chip.end(out)) return;
    for (uint32_t i = 0; i < n; i++) {
        const int32_t v  = (out[0][i] + out[1][i] + out[2][i]) * gain;
        u.mix_l[i]      += v;
        u.mix_r[i]      += v;
    }
}

void box1_run(Unit& u, Box<1>& box, Gen1 gen, void* chip, int32_t* l, int32_t* r, uint32_t n) {
    int16_t* const out[1] = {u.sc->fm[0]};
    auto make             = [&](uint32_t k) {
        gen(chip, out[0], k);
        return 1u;
    };
    mono_run(make, box, out, 1, u.span, u.recip, u.gain, l, r, n);
}

void box2_run(Unit& u, Box<2>& box, Gen2 gen, void* chip, int32_t* l, int32_t* r, uint32_t n) {
    int16_t* const out[2] = {u.sc->fm[0], u.sc->fm[1]};
    auto make             = [&](uint32_t k) {
        gen(chip, out[0], out[1], k);
        return 3u;
    };
    stereo_run(make, [](uint32_t c) { return c == 0 ? 1u : 2u; }, box, out, 2, u.span, u.recip, u.gain, l, r, n);
}

// Чип со стерео в 32 разрядах на частоте выше выхода: в усреднитель - без
// двух младших разрядов, с запасом от переполнения суммы.
void wide2_run(Unit& u, Box<2>& box, GenW gen, void* chip, int32_t* l, int32_t* r, uint32_t n) {
    auto narrow = [](int32_t v) {
        v >>= 2;
        return v > (1 << 18) ? (1 << 18) : v < -(1 << 18) ? -(1 << 18) : v;
    };
    for (uint32_t i = 0; i < n;) {
        const uint32_t m     = n - i < box_room(u.span) ? n - i : box_room(u.span);
        const uint32_t fresh = box.fresh(m, u.span);
        if (fresh != 0) gen(chip, u.sc->wide[0], u.sc->wide[1], fresh);
        uint32_t k = 0;
        for (uint32_t j = 0; j < m; j++, i++) {
            int64_t acc[2];
            box.take(u.span, acc, [&](int32_t* cur) {
                cur[0] = narrow(u.sc->wide[0][k]);
                cur[1] = narrow(u.sc->wide[1][k]);
                k++;
            });
            l[i] += static_cast<int32_t>(static_cast<int64_t>(box_mean8(acc[0], u.recip)) * u.gain / 8);
            r[i] += static_cast<int32_t>(static_cast<int64_t>(box_mean8(acc[1], u.recip)) * u.gain / 8);
        }
    }
}

} // namespace soundsinth::vgm
