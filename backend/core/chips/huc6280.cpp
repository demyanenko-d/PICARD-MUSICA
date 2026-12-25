// SPDX-License-Identifier: MIT
#include "core/chips/huc6280.h"

#include <cstring>
#include <new>

#include "core/chips/bit_table.h"

namespace soundsinth::chips {

namespace {

// Громкость по сумме уровней канала, стороны и общей (0-91), шаг 1.0581 дБ:
// 32768 * 10^(-(91 - i) * 1.0581 / 20). Ослабление от 31 шага (i <= 60) -
// тишина, как у железа (MAME, Mednafen, Mesen2); у Ootake порога нет.
constexpr int32_t kVolume[92] = {0,    0,    0,    0,    0,    0,    0,     0,     0,     0,     0,     0,     0,     0,     0,     0,    0,    0,    0,
                                 0,    0,    0,    0,    0,    0,    0,     0,     0,     0,     0,     0,     0,     0,     0,     0,    0,    0,    0,
                                 0,    0,    0,    0,    0,    0,    0,     0,     0,     0,     0,     0,     0,     0,     0,     0,    0,    0,    0,
                                 0,    0,    0,    0,    847,  957,  1081,  1221,  1380,  1558,  1760,  1989,  2246,  2537,  2866,  3237, 3657, 4131, 4666,
                                 5270, 5953, 6724, 7596, 8580, 9691, 10947, 12365, 13967, 15776, 17820, 20129, 22737, 25682, 29009, 32768};

// Множители шума сдвигами: около 0.5 на самой высокой частоте шума
// (noise_frq 0), около 1.0 на прочих.
inline int32_t noise_gain_fast(int32_t x) {
    return (x >> 1) + (x >> 12) + (x >> 14);
}
inline int32_t noise_gain(int32_t x) {
    return x + (x >> 11) + (x >> 14) + (x >> 15);
}

constexpr double kFade = 0.305998999951; // остаток DDA при выключении
// Волна после сброса: -14 у всех, у канала 4 (шумового) - 17.
constexpr int32_t kWaveReset    = -14;
constexpr int32_t kWaveResetCh4 = 17;
// Шаг фазы: 2^27 на период волны из 32 отсчётов, делитель частоты f.
constexpr double kPhaseScale  = 65536.0 * 256.0 * 8.0;
constexpr uint32_t kWaveStep  = 1u << 27; // фаза на отсчёт волны
constexpr uint32_t kNoiseStep = 1u << 17; // и на бит шума
// Уровень в строке разностей - с 2 дробными разрядами против отсчёта выхода
// (сумма каналов / 128, как у Ootake).
constexpr int32_t kLevelShift = 5;
constexpr int32_t kOutShift   = 2;

// Шаг фазы: у тона выше половины частоты выхода - ноль, он звучит средним
// уровнем волны.
inline uint32_t phase_step(double step) {
    return step < 2147483648.0 ? static_cast<uint32_t>(step + 0.5) : 0u;
}

} // namespace

void Huc6280::init(uint32_t clock, uint32_t rate, bool honey) {
    new (this) Huc6280();
    // Шум: младший разряд 15-разрядного регистра сдвига с начальным 0x100 на
    // каждом из 32768 шагов, битами.
    uint32_t reg = 0x100;
    for (uint32_t i = 0; i < 32768; i++) {
        const uint32_t bit0 = reg & 1u, bit1 = (reg >> 1) & 1u;
        reg = (reg >> 1) | ((bit0 ^ bit1) << 14);
        if (bit0 != 0) bit_set(noise_, i);
    }
    honey_    = honey;
    resample_ = static_cast<double>(clock) / rate;
    lfo_f0_   = 0;
    lfo_f1_   = 0;
    for (Channel& c : ch_) {
        for (int8_t& w : c.wave) {
            w = kWaveReset;
        }
    }
    for (int8_t& w : ch_[3].wave) {
        w = kWaveResetCh4;
    }
}

// Сторона или общая громкость 0 - тишина: у железа 4-разрядный 0 - это 31
// шаг ослабления (scale_tab MAME, Mednafen), у Ootake - 30.
void Huc6280::levels(Channel& c) const {
    c.out_l = main_l_ != 0 && c.volume_l != 0 ? kVolume[c.volume + (main_l_ + c.volume_l) * 2] : 0;
    c.out_r = main_r_ != 0 && c.volume_r != 0 ? kVolume[c.volume + (main_r_ + c.volume_r) * 2] : 0;
}

uint32_t Huc6280::delta_of(uint32_t frq) const {
    // Делитель - N, ноль - 4096 (MAME, Mednafen; у Ootake N - 1).
    const uint32_t f = frq != 0 ? frq : 4096u;
    return phase_step(kPhaseScale * resample_ / f);
}

void Huc6280::write(uint8_t reg, uint8_t data) {
    const uint8_t r = reg & 15u;
    switch (r) {
        case 0:
            sel_ = data & 7u;
            break;
        case 1:
            main_l_ = (data >> 4) & 0x0fu;
            main_r_ = data & 0x0fu;
            for (Channel& x : ch_) {
                levels(x);
            }
            break;
        case 8:
            lfo_frq_ = data;
            break;
        case 9:
            if ((data & 0x80u) != 0) ch_[1].phase = 0;
            lfo_ctrl_ = data & 7u;
            if ((lfo_ctrl_ & 4u) != 0) lfo_ctrl_ = 0;
            break;
        default:
            break;
    }
    // Регистры 2-7 - выбранного канала; sel_ 6 и 7 каналов не выбирает.
    if (r < 2 || r > 7 || sel_ >= kChannels) return;
    Channel& c = ch_[sel_];
    switch (r) {
        case 2:
        case 3:
            c.frq   = r == 2 ? (c.frq & ~0xffu) | data : (c.frq & ~0xf00u) | ((data & 0x0fu) << 8);
            c.delta = delta_of(c.frq);
            break;
        case 4: {
            if (honey_ && c.on && data == 0) {
                if ((main_l_ & 1u) == 0) c.volume_l = 0;
                if ((main_r_ & 1u) == 0) c.volume_r = 0;
            }
            c.on = (data & 0x80u) != 0;
            if (c.dda && (data & 0x40u) == 0) {
                fade_l_[sel_] = static_cast<int32_t>(static_cast<double>(c.dda_sample * c.out_l) * kFade);
                fade_r_[sel_] = static_cast<int32_t>(static_cast<double>(c.dda_sample * c.out_r) * kFade);
            }
            c.dda = (data & 0x40u) != 0;
            if ((data & 0xc0u) == 0x40u) {
                c.wave_index = 0;
                if (wave_crash_) {
                    for (int8_t& w : c.wave) {
                        w = kWaveReset;
                    }
                    wave_crash_ = false;
                }
            }
            c.volume = data & 0x1fu;
            levels(c);
            break;
        }
        case 5:
            c.volume_l = (data >> 4) & 0x0fu;
            c.volume_r = data & 0x0fu;
            levels(c);
            break;
        case 6: {
            uint32_t d  = data & 0x1fu;
            wave_crash_ = false;
            if (!c.on) {
                c.wave[c.wave_index++]  = static_cast<int8_t>(17 - static_cast<int32_t>(d));
                c.wave_index           &= 0x1fu;
            }
            if (c.dda) {
                // Тот же ЦАП, что у волны, середина 16 - ноль; без среза и
                // усиления Ootake (MAME, Mednafen).
                c.dda_sample = 16 - static_cast<int32_t>(d);
                if (!c.on) wave_crash_ = true;
            }
            break;
        }
        case 7:
            if (sel_ >= 4) { // шум - только у каналов 4 и 5
                c.noise_on    = (data & 0x80u) != 0;
                c.noise_frq   = 0x1fu - (data & 0x1fu);
                c.noise_delta = static_cast<uint32_t>(2048.0 * resample_ / (c.noise_frq != 0 ? c.noise_frq : 1u) + 0.5);
            }
            break;
        default:
            break;
    }
}

void Huc6280::put(uint32_t i, uint32_t idx, uint32_t phase) {
    Channel& c = ch_[i];
    int32_t vl = 0, vr = 0;
    if (sounds(i)) {
        if (c.noise_on && !c.dda) {
            const int32_t s = bit_at(noise_, c.phase >> 17) != 0 ? -18 : -1;
            vl              = c.noise_frq == 0 ? noise_gain_fast(s * c.out_l) : noise_gain(s * c.out_l);
            vr              = c.noise_frq == 0 ? noise_gain_fast(s * c.out_r) : noise_gain(s * c.out_r);
        } else {
            int32_t s = c.dda_sample;
            if (!c.dda) {
                s = c.wave[c.phase >> 27];
                if (c.delta == 0) {
                    s = 0;
                    if (c.frq != 0) { // частоту писали: тон выше слышимого
                        for (const int8_t w : c.wave) {
                            s += w;
                        }
                        s /= 32;
                    }
                }
                if (c.frq < 128) s -= s >> 2;
            }
            vl = s * c.out_l;
            vr = s * c.out_r;
        }
    }
    vl = (vl + fade_l_[i]) >> kLevelShift;
    vr = (vr + fade_r_[i]) >> kLevelShift;
    out_.step(0, idx, phase, vl - c.last_l);
    out_.step(1, idx, phase, vr - c.last_r);
    c.last_l = vl;
    c.last_r = vr;
}

void Huc6280::advance(uint32_t i, uint32_t n) {
    Channel& c = ch_[i];
    if (!sounds(i) || c.dda) return;
    const uint32_t size  = c.noise_on ? kNoiseStep : kWaveStep;
    const uint32_t delta = c.noise_on ? c.noise_delta : c.delta;
    const uint32_t end   = c.phase + delta * n;
    if ((c.out_l | c.out_r) != 0) {
        wave_steps(size - (c.phase & (size - 1u)), size, delta, n, [&](uint32_t idx, uint32_t phase) {
            c.phase = (c.phase & ~(size - 1u)) + size;
            put(i, idx, phase);
        });
    }
    c.phase = end;
}

// LFO: частоту канала 1 сдвигает волна канала 2, посчитано по отсчётам.
void Huc6280::advance_lfo(uint32_t n) {
    Channel& c = ch_[0];
    if (!c.on || c.dda || c.noise_on) return;
    const double k    = kPhaseScale * resample_;
    const uint32_t f1 = ch_[1].frq * lfo_frq_;
    if (f1 > 0 && f1 != lfo_f1_) {
        lfo_f1_    = f1;
        lfo_step1_ = phase_step(k / f1);
    }
    for (uint32_t j = 0; j < n; j++) {
        const int32_t lfo = ch_[1].wave[ch_[1].phase >> 27] * (1 << ((lfo_ctrl_ - 1u) << 1));
        const int32_t f0  = static_cast<int32_t>(c.frq) + lfo;
        // Деление - только на смене частоты: f0 меняет отсчёт волны канала 2.
        if (f0 > 0) {
            if (f0 != lfo_f0_) {
                lfo_f0_    = f0;
                lfo_step0_ = phase_step(k / f0);
            }
            const uint32_t end = c.phase + lfo_step0_;
            wave_steps(kWaveStep - (c.phase & (kWaveStep - 1u)), kWaveStep, lfo_step0_, 1, [&](uint32_t, uint32_t phase) {
                c.phase = (c.phase & ~(kWaveStep - 1u)) + kWaveStep;
                put(0, j, phase);
            });
            c.phase = end;
        }
        if (f1 > 0) ch_[1].phase += lfo_step1_;
    }
}

void Huc6280::render(Row* rows, int32_t* l, int32_t* r, int32_t gain, uint32_t n) {
    out_.begin(n, rows);
    // Остаток DDA уходит к нулю на единицу за отсчёт.
    auto fade = [n](int32_t& v) {
        const auto k = static_cast<int32_t>(n);
        v            = v > k ? v - k : v < -k ? v + k : 0;
    };
    for (uint32_t i = 0; i < kChannels; i++) {
        put(i, 0, 0); // записи перед этим куском
        fade(fade_l_[i]);
        fade(fade_r_[i]);
        if (i == 0 && lfo_ctrl_ > 0) {
            advance_lfo(n);
        } else {
            advance(i, n);
        }
    }
    out_.end([&](uint32_t i, const int32_t* v) {
        l[i] += (v[0] >> kOutShift) * gain;
        r[i] += (v[1] >> kOutShift) * gain;
    });
}

uint32_t Huc6280::heard() const {
    uint32_t n = 0;
    for (const Channel& c : ch_) {
        n += c.on && (c.out_l | c.out_r) != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
