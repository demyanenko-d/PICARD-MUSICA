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

SOUNDSINTH_COLD Opl3Unit::Opl3Unit(const Unit& u, const Blocks&) : Unit(u), chip(spec.kind == Chip::Opl3) {
    set_span(*this, chips::Opl3Chip::divider(chip.opl3));
}

// Каждый кусок заново готовит все каналы. Когда записи идут через 1-3
// отсчёта на 18 звучащих каналах, это дороже самого звука, и буфер выхода
// пустел. Плотная очередь записей поэтому действует раньше своего места, но
// меньше чем на kCrowdGap отсчётов (0.36 мс); порядок записей прежний. У чипа
// в 9 каналов сам звук вдвое дешевле, и запаса на куски вдвое больше.
bool Opl3Unit::crowded(uint32_t at) {
    if (done == 0) cost = 0;
    if (at <= done) return true;
    if (cost >= (chip.opl3 ? kCrowdCost : 2u * kCrowdCost) && at - done < kCrowdGap) return true;
    cost += chip.live;
    return false;
}

namespace {

// Запись в FM чипа c. Таймеры и повтор значения звука не меняют, а запись
// режет пачку.
template <class C>
void fm_write(C& c, uint32_t at, uint32_t reg, uint8_t b) {
    if ((reg >= 0x02 && reg <= 0x04) || c.chip.fm.engine.regs().read(static_cast<uint16_t>(reg)) == b) return;
    if (!c.crowded(at)) run_to(c, at);
    c.chip.fm.write(reg, b);
}

} // namespace

void Opl3Unit::write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t /*d*/) {
    if (!chip.opl3) {
        // YM3812 даёт формы волны только при разряде 5 регистра 1, у
        // YM3526 их нет; движок OPL3 даёт всегда.
        if (a == 0x01) chip.wave = (b & 0x20u) != 0 && spec.id != kYm3526;
        if (a >= 0xe0 && a <= 0xf5 && !chip.wave) b = 0;
    }
    // Вторая команда OPL3 - второй банк регистров; пока NEW = 0, туда проходит
    // только сам NEW (0x105), прочее чип пишет в первый.
    const bool second  = cmd != spec.cmd;
    const bool open    = second && a == 0x05 ? (b & 1u) != 0 : chip.bank2;
    const uint32_t reg = bank_reg(second && (open || a == 0x05), a);
    chip.bank2         = open;
    fm_write(*this, at, reg, b);
}

void Opl3Unit::run(int32_t* l, int32_t* r, uint32_t n) {
    chip.run({span, recip}, sc->fm, gain, l, r, n);
}

SOUNDSINTH_COLD Y8950Unit::Y8950Unit(const Unit& u, const Blocks& blocks) : Opl3Unit(u, blocks), memory(blocks, spec.second, 0, 0x88) {
    memory.ram = &ram;
    adpcm.reset();
    // ADPCM-B идёт на частоте отсчётов FM.
    set_span(*this, 72);
}

void Y8950Unit::write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) {
    if (a == 0x08) {
        // Регистр поделён: младшая тетрада - ADPCM-B, старшие разряды - FM.
        run_to(*this, at);
        adpcm.write(1, static_cast<uint8_t>((b & 0x0fu) | 0x80u));
        chip.fm.write(a, b & 0xc0u);
    } else if ((a >= 0x07 && a <= 0x12) || (a >= 0x15 && a <= 0x17)) {
        // Пока ADPCM стоит, звук меняет только его пуск. Музыка MSX в начале
        // грузит сэмплы по байту на отсчёт: с разрезом на каждом первая
        // секунда считалась дольше двух.
        if (playing(adpcm) != 0 || (a == 0x07 && (b & 0x80u) != 0)) run_to(*this, at);
        adpcm.write(a - 0x07u, b);
    } else if (a < 0x18 || a > 0x1a) {
        // 0x18-0x1A - ввод-вывод; форм волны у чипа нет.
        fm_write(*this, at, a, a >= 0xe0 && a <= 0xf5 ? uint8_t{0} : b);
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
