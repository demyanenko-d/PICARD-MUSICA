// SPDX-License-Identifier: MIT
#include "core/vgm/vgm_opn.h"

namespace soundsinth::vgm {

Opn::Opn(const Unit& u, const Blocks&) : Unit(u), ssg_gain((kSsgGain * spec.ssg_volume) >> 8) {
    // SSG считает на сетке двух входов: самый быстрый его такт.
    ssg.init(spec.clock * 2u, true, kRate);
    divider();
}

void Opn::divider() {
    static constexpr uint8_t kFm[4]    = {24, 24, 72, 36};
    static constexpr uint8_t kShift[4] = {0, 0, 2, 1};
    set_span(*this, kFm[sel]);
    ssg.set_period_shift(kShift[sel]);
}

void Opn::write(uint32_t at, uint8_t, uint8_t a, uint8_t b, uint8_t) {
    if (a < AyChip::kRegs) {
        ay_write(ssg, at, a, b);
    } else if (a >= 0x2d && a <= 0x2f) {
        // Выбор делителя: 0x2D и 0x2E ставят по разряду, 0x2F
        // сбрасывает оба; байт данных не значит ничего.
        const uint8_t next = a == 0x2f ? uint8_t{0} : static_cast<uint8_t>(sel | (a == 0x2d ? 2u : 1u));
        if (next != sel) {
            run_to(*this, at);
            ssg.run_to(ssg.units_at(at));
            sel = next;
            divider();
        }
    } else if (uint8_t v = b; ymfm::ym2203_on_opna(a, v)) {
        shadow_write(*this, at, a, v);
    }
}

void Opn::run(int32_t* l, int32_t* r, uint32_t n) {
    int16_t* out[Opna::CHANNELS] = {};
    rows(out, sc->psg.out + AyChip::kChannels, kChannels);
    mono_run([&](uint32_t k) { return fm.engine.generate_channels((1u << kChannels) - 1u, out, k, 1u << 24, 0, 32767); }, box, out, kChannels, span, recip,
             gain, l, r, n);
}

void Opn::end(uint32_t n) {
    run_to(*this, n);
    ay_end(ssg, *this, ssg_gain, n);
}

Opnb::Opnb(const Unit& u, const Blocks& blocks)
    : Unit(u)
    , opna(spec.kind == Chip::Ym2608)
    , rom(blocks, spec.second, 0x82, opna ? 0x81 : 0x83)
    , pcm_a(rom, opna ? 0u : 8u)
    , pcm_b(rom, opna ? 0u : 8u)
    , fm_mask(opna      ? 0x07
              : spec.ym ? 0x3f
                        : 0x36)
    , ssg_gain((kSsgGain * spec.ssg_volume) >> 8) {
    pcm_a.reset();
    pcm_b.reset();
    if (opna) {
        // Шесть ритм-сэмплов в ПЗУ чипа: бочка, малый, тарелка,
        // хай-хэт, том, римшот.
        static constexpr uint16_t kDrum[6][2] = {{0x0000, 0x01bf}, {0x01c0, 0x043f}, {0x0440, 0x1b7f}, {0x1b80, 0x1cff}, {0x1d00, 0x1f7f}, {0x1f80, 0x1fff}};
        rom.rhythm                            = g_rhythm_rom;
        for (uint8_t i = 0; i < 6; i++) {
            pcm_a.set_start_end(i, kDrum[i][0], kDrum[i][1]);
        }
    }
    // Такт SSG - четверть входа.
    ssg.init(spec.clock / 4u, true, kRate);
    set_span(*this, 144);
}

void Opnb::write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t) {
    const bool hi = cmd != spec.cmd; // второй банк регистров
    if (!hi && a < 0x10) {
        // SSG; 0x0E и 0x0F - порты ввода-вывода.
        if (a < 0x0e) ay_write(ssg, at, a, b);
    } else if (opna) {
        write_opna(at, hi, a, b);
    } else if (!hi && a < 0x1c) {
        // ADPCM-B: память у чипа всегда внешняя, записи в неё нет.
        run_to(*this, at);
        pcm_b.write(a & 0x0fu, a == 0x10 ? static_cast<uint8_t>((b | 0x20u) & ~0x40u) : b);
    } else if (hi && a < 0x30) {
        run_to(*this, at);
        pcm_a.write(a & 0x3fu, b);
    } else if (hi || a > 0x1c) {
        // 0x1C первого банка - сброс признаков конца сэмпла.
        shadow_write(*this, at, (hi ? 0x100u : 0u) | a, b);
    }
}

void Opnb::write_opna(uint32_t at, bool hi, uint8_t a, uint8_t b) {
    if (!hi && a < 0x20) {
        // Ритм; без образа ПЗУ сэмплов он молчит.
        if (rom.rhythm == nullptr) return;
        run_to(*this, at);
        pcm_a.write(a & 0x0fu, b);
    } else if (!hi && a == 0x29) {
        // Разряд 7 - режим шести каналов FM, остальное - прерывания.
        const uint8_t mask = (b & 0x80u) != 0 ? 0x3f : 0x07;
        if (mask == fm_mask) return;
        run_to(*this, at);
        fm_mask = mask;
    } else if (hi && a < 0x10) {
        run_to(*this, at);
        pcm_b.write(a, b);
    } else if (!hi || a > 0x10) {
        // 0x10 второго банка - признаки прерываний; делитель входа
        // (0x2D-0x2F) тень отбрасывает: журналы пишут только 0x2D,
        // он и так по умолчанию.
        shadow_write(*this, at, (hi ? 0x100u : 0u) | a, b);
    }
}

void Opnb::run(int32_t* l, int32_t* r, uint32_t n) {
    // Строки - рядом с выходами SSG: его строки разностей живут весь батч.
    static_assert(AyChip::kChannels + Opna::CHANNELS + 2u <= SaaChip::kOutputs, "the YM2610 rows fit beside the SSG outputs");
    int16_t* out[Opna::CHANNELS + 2u];
    rows(out, sc->psg.out + AyChip::kChannels, Opna::CHANNELS + 2u);
    // FM и ADPCM-B - со сдвигом на разряд, как сводит чип, ADPCM-A - без сдвига.
    // У YM2608 идут все шесть каналов, и вне режима шести: каналы 4-6
    // тогда только не слышны.
    const uint32_t made = opna ? 0x3fu : fm_mask;
    stereo_run([&](uint32_t k) { return fm.engine.generate_channels(made, out, k, 1u << 24, 1, 32767); },
               [&](uint32_t c) { return ((fm_mask >> c) & 1u) != 0 ? sides(fm.engine.regs(), c) : 0u; }, box, out, Opna::CHANNELS, span, recip, gain, l, r, n);
    // ADPCM-A и ADPCM-B: сумма сторон на каждом отсчёте FM.
    int16_t* const pcm[2] = {out[Opna::CHANNELS], out[Opna::CHANNELS + 1u]};
    auto make             = [&](uint32_t k) {
        int32_t any = 0;
        for (uint32_t i = 0; i < k; i++) {
            if (third == 0) {
                pcm_a.clock(half ? 0x0f : 0x3f);
                half = opna && !half;
            }
            third = third == 2 ? uint8_t{0} : static_cast<uint8_t>(third + 1u);
            pcm_b.clock();
            ymfm::ymfm_output<2> o;
            pcm_a.output(o.clear(), 0x3f);
            pcm_b.output(o, 1);
            o.clamp16();
            pcm[0][i]  = static_cast<int16_t>(o.data[0]);
            pcm[1][i]  = static_cast<int16_t>(o.data[1]);
            any       |= o.data[0] | o.data[1];
        }
        return any != 0 ? 3u : 0u;
    };
    stereo_run(make, [](uint32_t c) { return c + 1u; }, pcm_box, pcm, 2, span, recip, gain, l, r, n);
}

void Opnb::end(uint32_t n) {
    run_to(*this, n);
    ay_end(ssg, *this, ssg_gain, n);
}

void Opn2::write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t) {
    if (cmd != spec.cmd || a < 0x2a || a > 0x2c) {
        shadow_write(*this, at, (cmd != spec.cmd ? 0x100u : 0u) | a, b);
        return;
    }
    // ЦАП: ядра FM запись не касается, батч FM не дробится.
    dac_run(at);
    if (a == 0x2a) {
        dac_write(b);
    } else if (a == 0x2b) {
        dac_on = (b & 0x80u) != 0;
    } else {
        dac_data = static_cast<uint16_t>((dac_data & ~1u) | ((b >> 3) & 1u));
    }
}

void Opn2::dac_run(uint32_t to) {
    for (int16_t* row = sc->fm[kChannels]; dac_done < to; dac_done++) {
        if (stream.s.running) stream_tick();
        row[dac_done] = dac_on ? static_cast<int16_t>(static_cast<int16_t>(dac_data << 7) >> 7) : kNoDac;
    }
}

SOUNDSINTH_NOINLINE void Opn2::stream_tick() {
    vgm::stream_tick(stream, blocks, [this](uint8_t v) { dac_write(v); });
}

void Opn2::stream_cmd(uint32_t at, const uint8_t* p) {
    stream_command(stream, blocks, p, 0x02, spec.second, [&] { dac_run(at); });
    // Цель потока - только ЦАП: регистр 0x2A первого банка.
    if (p[0] == 0x90 && stream.s.id == p[1] && (stream.port != 0x00 || stream.reg != 0x2a)) stream.s.id = 0xff;
}

void Opn2::run(int32_t* l, int32_t* r, uint32_t n) {
    dac_run(done + n);
    int16_t* out[Opna::CHANNELS] = {};
    rows(out, sc->fm, kChannels);
    // Ступенька ЦАП YM2612: отрицательный отсчёт канала сдвинут на -7
    // (в микросхеме +4 и -3: постоянная +4 на канал - щелчок на старте
    // каждого трека, разрыв у нуля тот же). У YM3438 её нет.
    const auto& regs   = fm.engine.regs();
    const int16_t* dac = sc->fm[kChannels] + done;
    const bool ladder  = !spec.ym;
    auto step_of       = [ladder](int32_t v) { return ladder && v < 0 ? v - 7 : v; };
    bool to_l[kChannels], to_r[kChannels];
    for (uint32_t c = 0; c < kChannels; c++) {
        const uint32_t co = ymfm::opna_registers::channel_offset(c);
        to_l[c]           = regs.ch_output_0(co) != 0;
        to_r[c]           = regs.ch_output_1(co) != 0;
    }
    const int32_t width = static_cast<int32_t>(span);
    for (uint32_t i = 0; i < n;) {
        const uint32_t m     = n - i < box_room(span) ? n - i : box_room(span);
        const uint32_t fresh = box.fresh(m, span);
        const uint32_t live  = fresh != 0 ? fm.engine.generate_channels((1u << kChannels) - 1u, out, fresh, 1u << 24, 5, 256) : 0u;
        // Каналы 1-5 со звуком.
        uint32_t on[kChannels], count = 0;
        for (uint32_t c = 0; c + 1u < kChannels; c++) {
            if (((live >> c) & 1u) != 0) on[count++] = c;
        }
        const bool six = ((live >> (kChannels - 1u)) & 1u) != 0;
        uint32_t k     = 0;
        auto next      = [&](int32_t* cur) {
            int32_t sl = 0, sr = 0;
            for (uint32_t q = 0; q < count; q++) {
                const uint32_t c  = on[q];
                const int32_t v   = step_of(out[c][k]);
                sl               += to_l[c] ? v : 0;
                sr               += to_r[c] ? v : 0;
            }
            cur[0] = sl;
            cur[1] = sr;
            cur[2] = six ? step_of(out[kChannels - 1u][k]) : 0;
            k++;
        };
        for (uint32_t j = 0; j < m; j++, i++) {
            int64_t acc[3];
            box.take(span, acc, next);
            if (dac[i] != kNoDac) acc[2] = static_cast<int64_t>(step_of(dac[i])) * width;
            l[i] += box_mean8(acc[0] + (to_l[kChannels - 1u] ? acc[2] : 0), recip) * gain / 8;
            r[i] += box_mean8(acc[1] + (to_r[kChannels - 1u] ? acc[2] : 0), recip) * gain / 8;
        }
    }
}

} // namespace soundsinth::vgm
