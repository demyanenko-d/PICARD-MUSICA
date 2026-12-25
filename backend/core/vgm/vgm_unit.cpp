// SPDX-License-Identifier: MIT
#include "core/vgm/vgm_unit.h"

namespace soundsinth::vgm {

SOUNDSINTH_NOINLINE void set_span(Unit& u, uint32_t divider) {
    constexpr uint64_t kMaxSpan = (kBatch - 2u) << 16;
    uint64_t span               = (static_cast<uint64_t>(u.spec.clock) << 16) / (static_cast<uint64_t>(divider) * kRate);
    if (span > kMaxSpan) span = kMaxSpan;
    if (span == 0) span = 1;
    u.span  = static_cast<uint32_t>(span);
    u.recip = (uint64_t{1} << (kRecipShift + kMeanFracBits)) / u.span;
}

void ay_end(AyChip& chip, Unit& u, int32_t gain, uint32_t n) {
    int16_t* out[AyChip::kChannels];
    rows(out, u.sc->psg.out, AyChip::kChannels);
    if (!chip.end(out)) return;
    if (u.spec.layout >= kAyMono) {
        for (uint32_t i = 0; i < n; i++) {
            const int32_t v  = (out[0][i] + out[1][i] + out[2][i]) * gain;
            u.mix_l[i]      += v;
            u.mix_r[i]      += v;
        }
        return;
    }
    // ACB: A слева, B справа, C пополам; ABC: B пополам. Веса в 1/256.
    static constexpr int32_t kSide[2][2][AyChip::kChannels] = {{{256, 0, 128}, {0, 256, 128}}, {{256, 128, 0}, {0, 128, 256}}};
    const int32_t(&l)[AyChip::kChannels]                    = kSide[u.spec.layout][0];
    const int32_t(&r)[AyChip::kChannels]                    = kSide[u.spec.layout][1];
    for (uint32_t i = 0; i < n; i++) {
        const int32_t a = out[0][i], b = out[1][i], c = out[2][i];
        u.mix_l[i] += ((a * l[0] + b * l[1] + c * l[2]) >> 8) * gain;
        u.mix_r[i] += ((a * r[0] + b * r[1] + c * r[2]) >> 8) * gain;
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
    stereo_run(make, [](uint32_t c) { return c == 0 ? kSideLeft : kSideRight; }, box, out, 2, u.span, u.recip, u.gain, l, r, n);
}

// Чип со стерео в 32 разрядах на частоте выше выхода: в усреднитель - без
// двух младших разрядов, с запасом от переполнения суммы.
void wide2_run(Unit& u, Box<2>& box, GenW gen, void* chip, int32_t* l, int32_t* r, uint32_t n) {
    auto narrow = [](int32_t v) {
        v >>= 2;
        return v > (1 << 18) ? (1 << 18) : v < -(1 << 18) ? -(1 << 18) : v;
    };
    for (uint32_t i = 0; i < n;) {
        const uint32_t m     = box_piece(u.span, n - i);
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
            l[i] += box_out_wide(acc[0], u.recip, u.gain);
            r[i] += box_out_wide(acc[1], u.recip, u.gain);
        }
    }
}

} // namespace soundsinth::vgm
