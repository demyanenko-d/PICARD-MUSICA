// SPDX-License-Identifier: MIT
#include "core/vgm/vgm_fm.h"
#include "platform/hot_path.h"

namespace soundsinth::vgm {

Opll::Opll(const Unit& u, const Blocks&) : Unit(u), core(intf, spec.ym), channels(spec.ym ? kVrc7Channels : kChannels) {
    core.engine().set_tables(soundsinth::chips::fm_tables());
    core.reset();
    set_span(*this, 72);
}

void Opll::write(uint32_t at, uint8_t, uint8_t a, uint8_t b, uint8_t) {
    run_to(*this, at);
    // Регистр ритма и регистры каналов 7-9: у VRC7 их нет.
    if (channels != kChannels && (a == 0x0e || (a >= 0x10 && (a & 0x0fu) >= kVrc7Channels))) return;
    core.engine().write(a, b);
    core.engine().latch_keyoff();
}

void Opll::run(int32_t* l, int32_t* r, uint32_t n) {
    int16_t* out[kChannels];
    rows(out, sc->fm, kChannels);
    mono_run<false>([&](uint32_t k) { return core.engine().generate_channels((1u << channels) - 1u, out, k, 1u << 24, 5, 256); }, box, out, channels, span,
                    recip, gain, l, r, n);
}

void Opm2151::write(uint32_t at, uint8_t, uint8_t a, uint8_t b, uint8_t) {
    if (opm_skip(shadow, a, b)) return;
    run_to(*this, at);
    fm.write(a, b);
}

// В окне сменного кода вместе с обвязкой OPM.
SOUNDSINTH_HOT_SWAP("opm")
void Opm2151::run(int32_t* l, int32_t* r, uint32_t n) {
    int16_t* out[Opm::CHANNELS];
    rows(out, sc->fm, Opm::CHANNELS);
    // Операторы - на частоте выхода (огибающие и LFO - на частоте чипа), как
    // у OPL: на треть меньше работы, чем счёт на 62.5 кГц с усреднением.
    const uint32_t live = fm.engine.generate_channels(Opm::ALL_CHANNELS, out, n, ratio, 0, 32767);
    const int16_t* left[Opm::CHANNELS];
    const int16_t* right[Opm::CHANNELS];
    uint32_t nl = 0, nr = 0;
    for (uint32_t ch = 0; ch < Opm::CHANNELS; ch++) {
        if (((live >> ch) & 1u) == 0) continue;
        const uint32_t s = sides(fm.engine.regs(), ch);
        if ((s & 1u) != 0) left[nl++] = out[ch];
        if ((s & 2u) != 0) right[nr++] = out[ch];
    }
    for (uint32_t i = 0; (nl | nr) != 0 && i < n; i++) {
        int32_t sl = 0, sr = 0;
        for (uint32_t q = 0; q < nl; q++) {
            sl += left[q][i];
        }
        for (uint32_t q = 0; q < nr; q++) {
            sr += right[q][i];
        }
        l[i] += soundsinth::sat_s16(sl) * gain;
        r[i] += soundsinth::sat_s16(sr) * gain;
    }
}

Opl::Opl(const Unit& u, const Blocks&)
    : Unit(u)
    , opl3(spec.kind == Chip::Opl3)
    , channels(opl3 ? Opl3::CHANNELS : 9u)
    , ratio(fm_ratio(spec.clock, opl3 ? 288 : 72)) {}

void Opl::write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t) {
    if (!opl3) {
        // YM3812 даёт формы волны только при разряде 5 регистра 1, у
        // YM3526 их нет; движок OPL3 даёт всегда.
        if (a == 0x01) wave = (b & 0x20u) != 0 && spec.id != kYm3526;
        if (a >= 0xe0 && a <= 0xf5 && !wave) b = 0;
    }
    run_to(*this, at);
    // Вторая команда OPL3 - второй банк регистров.
    fm.write((cmd != spec.cmd ? 0x100u : 0u) | a, b);
}

SOUNDSINTH_NOINLINE void Opl::run(int32_t* l, int32_t* r, uint32_t n) {
    int16_t* out[Opl3::CHANNELS] = {};
    rows(out, sc->fm, channels);
    const uint32_t live = fm.engine.generate_channels((1u << channels) - 1u, out, n, ratio, opl3 ? 0 : 1, 32767);
    // Выходы канала A и C сводятся в левую сторону, B и D - в правую.
    // OPL3 без режима OPL3 (NEW = 0) шлёт канал во все четыре выхода -
    // уровень вдвое; так сводит VGMPlay на ядре MAME. У OPL2 выход
    // один: канал идёт в каждую сторону по разу.
    // Каждый выход - своя цифровая сумма, ограниченная шкалой ЦАП, как в
    // микросхеме и ymfm.
    const auto& regs = fm.engine.regs();
    const bool four  = opl3 && regs.newflag() == 0;
    const int16_t* src[Opl3::CHANNELS];
    uint8_t to[Opl3::CHANNELS];
    uint32_t m = 0;
    for (uint32_t c = 0; c < channels; c++) {
        if (((live >> c) & 1u) == 0) continue; // в канале тишина
        const uint32_t co = ymfm::opl3_registers::channel_offset(c);
        src[m]            = out[c];
        to[m++]           = static_cast<uint8_t>(four ? 0x0fu
                                                      : (regs.ch_output_0(co) != 0 ? 1u : 0u) | (regs.ch_output_1(co) != 0 ? 2u : 0u) |
                                                            (regs.ch_output_2(co) != 0 ? 4u : 0u) | (regs.ch_output_3(co) != 0 ? 8u : 0u));
    }
    for (uint32_t i = 0; m != 0 && i < n; i++) {
        int32_t a = 0, b = 0, c = 0, d = 0;
        for (uint32_t q = 0; q < m; q++) {
            const int32_t v  = src[q][i];
            const uint8_t o  = to[q];
            a               += (o & 1u) != 0 ? v : 0;
            b               += (o & 2u) != 0 ? v : 0;
            c               += (o & 4u) != 0 ? v : 0;
            d               += (o & 8u) != 0 ? v : 0;
        }
        l[i] += (soundsinth::sat_s16(a) + soundsinth::sat_s16(c)) * gain;
        r[i] += (soundsinth::sat_s16(b) + soundsinth::sat_s16(d)) * gain;
    }
}

Y8950::Y8950(const Unit& u, const Blocks& blocks) : Opl(u, blocks), memory(blocks, spec.second, 0, 0x88) {
    adpcm.reset();
    // ADPCM-B идёт на частоте отсчётов FM.
    set_span(*this, 72);
}

void Y8950::write(uint32_t at, uint8_t, uint8_t a, uint8_t b, uint8_t) {
    run_to(*this, at);
    if (a == 0x08) {
        // Регистр поделён: младшая тетрада - ADPCM-B, старшие разряды - FM.
        adpcm.write(1, static_cast<uint8_t>((b & 0x0fu) | 0x80u));
        fm.write(a, b & 0xc0u);
    } else if ((a >= 0x07 && a <= 0x12) || (a >= 0x15 && a <= 0x17)) {
        adpcm.write(a - 0x07u, b);
    } else if (a < 0x18 || a > 0x1a) {
        // 0x18-0x1A - ввод-вывод; форм волны у чипа нет.
        fm.write(a, a >= 0xe0 && a <= 0xf5 ? uint8_t{0} : b);
    }
}

void Y8950::run(int32_t* l, int32_t* r, uint32_t n) {
    Opl::run(l, r, n);
    // ADPCM-B - поверх FM, на частоте чипа: отсчёт движка сдвинут на три
    // разряда, как в ymfm, и идёт в обе стороны.
    int16_t* const row[1] = {sc->fm[Opl3::CHANNELS - 1u]};
    auto make             = [&](uint32_t k) {
        for (uint32_t i = 0; i < k; i++) {
            ymfm::ymfm_output<1> o;
            adpcm.clock();
            adpcm.output(o.clear(), 3);
            row[0][i] = static_cast<int16_t>(o.clamp16().data[0]);
        }
        return 1u;
    };
    mono_run(make, box, row, 1, span, recip, gain, l, r, n);
}

} // namespace soundsinth::vgm
