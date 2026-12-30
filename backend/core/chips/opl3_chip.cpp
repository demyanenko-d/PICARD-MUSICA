// SPDX-License-Identifier: MIT
#include "core/chips/opl3_chip.h"

namespace soundsinth::chips {

BoxRate box_rate(uint32_t clock, uint32_t divider) {
    constexpr uint64_t kMaxSpan = (kFmBatch - 2u) << 16;
    uint64_t span               = (static_cast<uint64_t>(clock) << 16) / (static_cast<uint64_t>(divider) * kSampleRateHz);
    if (span > kMaxSpan) span = kMaxSpan;
    if (span == 0) span = 1;
    BoxRate r;
    r.span  = static_cast<uint32_t>(span);
    r.recip = (uint64_t{1} << (kRecipShift + kMeanFracBits)) / r.span;
    return r;
}

SOUNDSINTH_COLD Opl3Chip::Opl3Chip(bool is_opl3) : opl3(is_opl3), channels(is_opl3 ? kChannels : 9u) {
    // YM3526, YM3812, Y8950: несущая берёт модулятор прошлого отсчёта чипа
    // (MAME fmopl, ymfm opl_registers); у OPL3 - нынешнего.
    fm.engine.regs().set_modulator_delay(!opl3);
}

SOUNDSINTH_NOINLINE void Opl3Chip::run(const BoxRate& rate, Rows& rows, int32_t gain, int32_t* l, int32_t* r, uint32_t n) {
    int16_t* out[Opl3Engine::CHANNELS] = {};
    for (uint32_t c = 0; c < channels; c++) {
        out[c] = rows[c];
    }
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
        const uint32_t m     = box_piece(rate.span, n - i);
        const uint32_t fresh = box.fresh(m, rate.span);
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
        this->live = q;
        uint32_t k = 0;
        for (uint32_t j = 0; j < m; j++, i++) {
            int64_t acc[2];
            box.take(rate.span, acc, [&](int32_t* cur) {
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
            l[i] += box_out(acc[0], rate.recip, gain);
            r[i] += box_out(acc[1], rate.recip, gain);
        }
    }
}

} // namespace soundsinth::chips
