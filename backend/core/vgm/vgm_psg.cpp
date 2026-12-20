// SPDX-License-Identifier: MIT
#include "core/vgm/vgm_psg.h"

#include <cmath>
#include <cstring>

namespace soundsinth::vgm {

void Sn76489Unit::write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t /*b*/, uint8_t /*d*/) {
    chip.run_to(chip.units_at(at));
    if (cmd != spec.cmd) {
        chip.write_stereo(a);
    } else {
        chip.write(a);
    }
}

void Sn76489Unit::end(uint32_t n) {
    int16_t* out[SnChip::kChannels];
    rows(out, sc->psg.out, SnChip::kChannels);
    if (!chip.end(out)) return;
    // Стерео Game Gear: разряды 4-7 - каналы слева, 0-3 - справа.
    const uint32_t mask = chip.stereo();
    int32_t gl[SnChip::kChannels], gr[SnChip::kChannels];
    for (uint32_t ch = 0; ch < SnChip::kChannels; ch++) {
        gl[ch] = (mask & (0x10u << ch)) != 0 ? gain : 0;
        gr[ch] = (mask & (1u << ch)) != 0 ? gain : 0;
    }
    // Один проход: сумма четырёх каналов на отсчёт.
    static_assert(SnChip::kChannels == 4, "four channels per sample below");
    for (uint32_t i = 0; i < n; i++) {
        const int32_t a = out[0][i], b = out[1][i], c = out[2][i], d = out[3][i];
        mix_l[i] += a * gl[0] + b * gl[1] + c * gl[2] + d * gl[3];
        mix_r[i] += a * gr[0] + b * gr[1] + c * gr[2] + d * gr[3];
    }
}

void Ay8910Unit::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) {
    if ((a & 0x7fu) < AyChip::kRegs) ay_write(chip, at, a & 0x0fu, b);
}

void Ay8910Unit::end(uint32_t n) {
    if (spec.layout >= kAyMono) {
        ay_end(chip, *this, gain, n);
        return;
    }
    // ACB: A слева, B справа, C пополам; ABC: B пополам. Веса в 1/256.
    static constexpr int32_t kSide[2][2][AyChip::kChannels] = {{{256, 0, 128}, {0, 256, 128}}, {{256, 128, 0}, {0, 128, 256}}};
    int16_t* out[AyChip::kChannels];
    rows(out, sc->psg.out, AyChip::kChannels);
    if (!chip.end(out)) return;
    const int32_t(&l)[AyChip::kChannels] = kSide[spec.layout][0];
    const int32_t(&r)[AyChip::kChannels] = kSide[spec.layout][1];
    for (uint32_t i = 0; i < n; i++) {
        const int32_t a = out[0][i], b = out[1][i], c = out[2][i];
        mix_l[i] += ((a * l[0] + b * l[1] + c * l[2]) >> 8) * gain;
        mix_r[i] += ((a * r[0] + b * r[1] + c * r[2]) >> 8) * gain;
    }
}

void Saa1099Unit::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) {
    chip.run_to(chip.units_at(at));
    chip.write_address(a & 0x7fu);
    chip.write_data(b);
}

void Saa1099Unit::end(uint32_t n) {
    int16_t* out[SaaChip::kOutputs];
    rows(out, sc->psg.out, SaaChip::kOutputs);
    if (!chip.end(out)) return;
    for (uint32_t i = 0; i < n; i++) {
        int32_t l = 0, r = 0;
        for (uint32_t ch = 0; ch < SaaChip::kChannels; ch++) {
            l += out[2u * ch][i];
            r += out[2u * ch + 1u][i];
        }
        mix_l[i] += l * gain;
        mix_r[i] += r * gain;
    }
}

SccUnit::SccUnit(const Unit& u, const Blocks&) : Unit(u) {
    chip.reset();
    set_span(*this, 16);
}

void SccUnit::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t d) {
    run_to(*this, at);
    chip.write(a & 0x7fu, b, d);
}

void SccUnit::run(int32_t* l, int32_t* r, uint32_t n) {
    box1_run(*this, box, [](void* c, int16_t* o, uint32_t k) { static_cast<SccChip*>(c)->generate(o, k); }, &chip, l, r, n);
}

void BeeperUnit::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t /*b*/, uint8_t /*d*/) {
    const int32_t y = (a & 0x80u) != 0 ? kLevel : 0;
    if (y == level) return;
    chips::blep_add(row, at, a & chips::kBlepPhaseMask, y - level);
    level = y;
    if (++toggles >= kLive) live = true;
}

void BeeperUnit::end(uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        acc             += row[i];
        const int32_t v  = acc * gain;
        mix_l[i]        += v;
        mix_r[i]        += v;
    }
    chips::blep_shift(row, n);
}

void SteDmaUnit::long_cmd(uint32_t at, const uint8_t* p) {
    if ((p[1] & 0x80u) != 0) {
        // LMC1992 с отсчёта at: 10^(-дБ/20); лишние смены за батч - в последнюю.
        Lmc& c = lmc[lmc_n < kLmcMax ? lmc_n++ : kLmcMax - 1u];
        c.at   = at;
        for (uint32_t i = 0; i < 2; i++) {
            c.g[i] = static_cast<int32_t>(static_cast<float>(kUnity) * std::pow(10.0f, -static_cast<float>(p[2 + i]) / 20.0f));
        }
        c.psg = p[4] != 0;
        return;
    }
    live = true;
    for (uint32_t i = 0; i < 2; i++) {
        const int32_t y = static_cast<int8_t>(p[2 + i]) * kStep;
        if (y == level[i]) continue;
        chips::blep_add(row[i], at, p[1] & chips::kBlepPhaseMask, y - level[i]);
        level[i] = y;
    }
}

// Отсчёты from..to: DMA в сумму, затем LMC1992 на всю сумму.
void SteDmaUnit::mix(uint32_t from, uint32_t to) {
    if (g[0] == kUnity && g[1] == kUnity && psg) {
        for (uint32_t i = from; i < to; i++) {
            acc[0]   += row[0][i];
            acc[1]   += row[1][i];
            mix_l[i] += acc[0] * gain;
            mix_r[i] += acc[1] * gain;
        }
        return;
    }
    for (uint32_t i = from; i < to; i++) {
        acc[0]          += row[0][i];
        acc[1]          += row[1][i];
        const int64_t l  = (psg ? mix_l[i] : 0) + acc[0] * gain;
        const int64_t r  = (psg ? mix_r[i] : 0) + acc[1] * gain;
        mix_l[i]         = static_cast<int32_t>((l * g[0]) >> 15);
        mix_r[i]         = static_cast<int32_t>((r * g[1]) >> 15);
    }
}

void SteDmaUnit::end(uint32_t n) {
    uint32_t from = 0;
    for (uint32_t k = 0; k < lmc_n; k++) {
        const uint32_t to = lmc[k].at < n ? lmc[k].at : n;
        mix(from, to);
        from = to;
        g[0] = lmc[k].g[0];
        g[1] = lmc[k].g[1];
        psg  = lmc[k].psg;
    }
    lmc_n = 0;
    mix(from, n);
    for (auto& r : row) {
        chips::blep_shift(r, n);
    }
}

} // namespace soundsinth::vgm
