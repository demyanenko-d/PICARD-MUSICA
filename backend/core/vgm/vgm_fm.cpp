// SPDX-License-Identifier: MIT
#include "core/vgm/vgm_fm.h"
#include "platform/hot_path.h"

namespace soundsinth::vgm {

// Вариант - VRC7: свой набор инструментов и шесть каналов.
SOUNDSINTH_COLD Ym2413Unit::Ym2413Unit(const Unit& u, const Blocks&) : Unit(u), core(intf, spec.variant), channels(spec.variant ? kVrc7Channels : kChannels) {
    core.engine().set_tables(chips::fm_tables());
    core.reset();
    set_span(*this, 72);
}

void Ym2413Unit::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) {
    run_to(*this, at);
    // Регистр ритма и регистры каналов 7-9: у VRC7 их нет.
    if (channels != kChannels && (a == 0x0e || (a >= 0x10 && (a & 0x0fu) >= kVrc7Channels))) return;
    core.engine().write(a, b);
    core.engine().latch_keyoff();
}

void Ym2413Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    int16_t* out[kChannels];
    rows(out, sc->fm, kChannels);
    mono_run<false>([&](uint32_t k) { return core.engine().generate_channels((1u << channels) - 1u, out, k, kRatioOne, kNineBitShift, kNineBitClip); }, box,
                    out, channels, span, recip, gain, l, r, n);
}

void Ym2151Unit::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) {
    if (opm_skip(shadow, a, b)) return;
    run_to(*this, at);
    fm.write(a, b);
}

// В окне сменного кода вместе с обвязкой OPM.
SOUNDSINTH_HOT_SWAP("opm")
void Ym2151Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    int16_t* out[OpmEngine::CHANNELS];
    rows(out, sc->fm, OpmEngine::CHANNELS);
    // Операторы - на частоте выхода (огибающие и LFO - на частоте чипа), как
    // у OPL: на треть меньше работы, чем счёт на 62.5 кГц с усреднением.
    const uint32_t live = fm.engine.generate_channels(OpmEngine::ALL_CHANNELS, out, n, ratio, 0, kClip16);
    const int16_t* left[OpmEngine::CHANNELS];
    const int16_t* right[OpmEngine::CHANNELS];
    uint32_t nl = 0, nr = 0;
    for (uint32_t ch = 0; ch < OpmEngine::CHANNELS; ch++) {
        if (((live >> ch) & 1u) == 0) continue;
        const uint32_t s = sides(fm.engine.regs(), ch);
        if ((s & kSideLeft) != 0) left[nl++] = out[ch];
        if ((s & kSideRight) != 0) right[nr++] = out[ch];
    }
    for (uint32_t i = 0; (nl | nr) != 0 && i < n; i++) {
        int32_t sl = 0, sr = 0;
        for (uint32_t q = 0; q < nl; q++) {
            sl += left[q][i];
        }
        for (uint32_t q = 0; q < nr; q++) {
            sr += right[q][i];
        }
        l[i] += util::sat_s16(sl) * gain;
        r[i] += util::sat_s16(sr) * gain;
    }
}

SOUNDSINTH_COLD Opl3Unit::Opl3Unit(const Unit& u, const Blocks&) : Unit(u), opl3(spec.kind == Chip::Opl3), channels(opl3 ? Opl3Engine::CHANNELS : 9u) {
    set_span(*this, opl3 ? 288 : 72);
    // YM3526, YM3812, Y8950: несущая берёт модулятор прошлого отсчёта чипа
    // (MAME fmopl, ymfm opl_registers); у OPL3 - нынешнего.
    fm.engine.regs().set_modulator_delay(!opl3);
}

void Opl3Unit::write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t /*d*/) {
    if (!opl3) {
        // YM3812 даёт формы волны только при разряде 5 регистра 1, у
        // YM3526 их нет; движок OPL3 даёт всегда.
        if (a == 0x01) wave = (b & 0x20u) != 0 && spec.id != kYm3526;
        if (a >= 0xe0 && a <= 0xf5 && !wave) b = 0;
    }
    run_to(*this, at);
    // Вторая команда OPL3 - второй банк регистров.
    fm.write(bank_reg(cmd != spec.cmd, a), b);
}

SOUNDSINTH_NOINLINE void Opl3Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    int16_t* out[Opl3Engine::CHANNELS] = {};
    rows(out, sc->fm, channels);
    // Выходы канала A и C сводятся в левую сторону, B и D - в правую.
    // OPL3 без режима OPL3 (NEW = 0) шлёт канал во все четыре выхода -
    // уровень вдвое; так сводит VGMPlay на ядре MAME. У OPL2 выход
    // один: канал идёт в каждую сторону по разу.
    // Каждый выход - своя цифровая сумма, ограниченная шкалой ЦАП, как в
    // микросхеме и ymfm; на каждом отсчёте чипа. У OPL3 (сдвиг 0) наша
    // сумма вдвое больше суммы чипа: предел - удвоенная шкала, иначе
    // громкие места резались на 6 дБ раньше, чем у MAME и Nuked.
    const auto& regs = fm.engine.regs();
    const bool four  = opl3 && regs.newflag() == 0;
    // Каналы по четыре оператора: выходы - из регистра C0 второго канала
    // пары (+3), как у Nuked-OPL3 и MAME. Разряды 0-2 - каналы 0-2, 3-5 - 9-11.
    const uint32_t fourop = opl3 ? regs.fourop_enable() : 0u;
    const uint32_t pairs  = (fourop & 7u) | ((fourop & 0x38u) << 6);
    const int32_t top     = opl3 ? 2 * INT16_MAX + 1 : INT16_MAX;
    auto sat              = [top](int32_t v) { return v > top ? top : v < -top - 1 ? -top - 1 : v; };
    for (uint32_t i = 0; i < n;) {
        const uint32_t m     = box_piece(span, n - i);
        const uint32_t fresh = fmbox.fresh(m, span);
        const uint32_t live  = fresh != 0 ? fm.engine.generate_channels((1u << channels) - 1u, out, fresh, kRatioOne, opl3 ? 0 : 1, kClip16) : 0u;
        const int16_t* src[Opl3Engine::CHANNELS];
        uint8_t to[Opl3Engine::CHANNELS];
        uint32_t q = 0;
        for (uint32_t c = 0; c < channels; c++) {
            if (((live >> c) & 1u) == 0) continue; // в канале тишина
            const uint32_t co = ymfm::opl3_registers::channel_offset(((pairs >> c) & 1u) != 0 ? c + 3u : c);
            src[q]            = out[c];
            // Выходы A-D - разряды 0-3 (A - левая сторона, B - правая).
            to[q++] = static_cast<uint8_t>(four ? 0x0fu
                                                : (regs.ch_output_0(co) != 0 ? 1u : 0u) | (regs.ch_output_1(co) != 0 ? 2u : 0u) |
                                                      (regs.ch_output_2(co) != 0 ? 4u : 0u) | (regs.ch_output_3(co) != 0 ? 8u : 0u));
        }
        uint32_t k = 0;
        for (uint32_t j = 0; j < m; j++, i++) {
            int64_t acc[2];
            fmbox.take(span, acc, [&](int32_t* cur) {
                int32_t a = 0, b = 0, c = 0, d = 0;
                for (uint32_t x = 0; x < q; x++) {
                    const int32_t v  = src[x][k];
                    const uint8_t o  = to[x];
                    a               += (o & 1u) != 0 ? v : 0;
                    b               += (o & 2u) != 0 ? v : 0;
                    c               += (o & 4u) != 0 ? v : 0;
                    d               += (o & 8u) != 0 ? v : 0;
                }
                cur[0] = sat(a) + sat(c);
                cur[1] = sat(b) + sat(d);
                k++;
            });
            l[i] += box_out(acc[0], recip, gain);
            r[i] += box_out(acc[1], recip, gain);
        }
    }
}

SOUNDSINTH_COLD Y8950Unit::Y8950Unit(const Unit& u, const Blocks& blocks) : Opl3Unit(u, blocks), memory(blocks, spec.second, 0, 0x88) {
    memory.ram = &ram;
    adpcm.reset();
    // ADPCM-B идёт на частоте отсчётов FM.
    set_span(*this, 72);
}

void Y8950Unit::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) {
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

void Y8950Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    Opl3Unit::run(l, r, n);
    // ADPCM-B - поверх FM, на частоте чипа: отсчёт движка сдвинут на три
    // разряда, как в ymfm, и идёт в обе стороны.
    int16_t* const row[1] = {sc->fm[Opl3Engine::CHANNELS - 1u]};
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
