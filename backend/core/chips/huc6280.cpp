// SPDX-License-Identifier: MIT
#include "core/chips/huc6280.h"

#include <cstring>

#include "core/chips/bit_table.h"

namespace soundsinth::chips {

namespace {

// Громкость по сумме уровней канала, стороны и общей (0-91), шаг 1.0581 дБ:
// 32768 * 10^(-(91 - i) * 1.0581 / 20).
constexpr int32_t kVolume[92] = {0,    0,    0,    0,    0,    0,    1,     1,     1,     1,     1,     1,     2,     2,     2,     3,    3,    3,    4,
                                 5,    5,    6,    7,    8,    9,    10,    11,    13,    15,    17,    19,    21,    24,    27,    31,   35,   40,   45,
                                 51,   58,   65,   74,   83,   94,   106,   120,   136,   154,   173,   196,   221,   250,   283,   319,  361,  408,  461,
                                 520,  588,  664,  750,  847,  957,  1081,  1221,  1380,  1558,  1760,  1989,  2246,  2537,  2866,  3237, 3657, 4131, 4666,
                                 5270, 5953, 6724, 7596, 8580, 9691, 10947, 12365, 13967, 15776, 17820, 20129, 22737, 25682, 29009, 32768};

// Множитель DDA около 1.227, сдвигами.
inline int32_t dda_gain(int32_t x) {
    return x + (x >> 3) + (x >> 4) + (x >> 5) + (x >> 7) + (x >> 12) + (x >> 14) + (x >> 15);
}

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
constexpr double kPhaseScale = 65536.0 * 256.0 * 8.0;

} // namespace

void Huc6280::init(uint32_t clock, uint32_t rate, bool honey) {
    *this = Huc6280{};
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
        for (int32_t& w : c.wave) {
            w = kWaveReset;
        }
    }
    for (int32_t& w : ch_[3].wave) {
        w = kWaveResetCh4;
    }
}

void Huc6280::levels(Channel& c) const {
    c.out_l = kVolume[c.volume + (main_l_ + c.volume_l) * 2];
    c.out_r = kVolume[c.volume + (main_r_ + c.volume_r) * 2];
}

uint32_t Huc6280::delta_of(uint32_t frq) const {
    const uint32_t f = (frq - 1u) & 0xfffu;
    return f != 0 ? static_cast<uint32_t>(kPhaseScale * resample_ / f + 0.5) : 0u;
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
                    for (int32_t& w : c.wave) {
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
                c.wave[c.wave_index++]  = 17 - static_cast<int32_t>(d);
                c.wave_index           &= 0x1fu;
            }
            if (c.dda) {
                if (d < 6) d = 6;
                c.dda_sample = 11 - static_cast<int32_t>(d);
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

void Huc6280::generate(int32_t* l, int32_t* r, uint32_t n) {
    for (uint32_t j = 0; j < n; j++) {
        int32_t sl = 0, sr = 0;
        for (uint32_t i = 0; i < kChannels; i++) {
            Channel& c = ch_[i];
            if (c.on && (i != 1 || lfo_ctrl_ == 0)) {
                if (c.dda) {
                    sl += dda_gain(c.dda_sample * c.out_l);
                    sr += dda_gain(c.dda_sample * c.out_r);
                } else if (c.noise_on) {
                    const uint32_t at = c.phase >> 17;
                    const int32_t s   = bit_at(noise_, at) != 0 ? -18 : -1;
                    if (c.noise_frq == 0) {
                        sl += noise_gain_fast(s * c.out_l);
                        sr += noise_gain_fast(s * c.out_r);
                    } else {
                        sl += noise_gain(s * c.out_l);
                        sr += noise_gain(s * c.out_r);
                    }
                    c.phase += c.noise_delta;
                } else if (c.delta != 0) {
                    int32_t s = c.wave[c.phase >> 27];
                    if (c.frq < 128) s -= s >> 2;
                    sl += s * c.out_l;
                    sr += s * c.out_r;
                    if (i == 0 && lfo_ctrl_ > 0) {
                        // LFO: частоту канала 1 сдвигает волна канала 2.
                        const int32_t lfo = ch_[1].wave[ch_[1].phase >> 27] << ((lfo_ctrl_ - 1u) << 1);
                        const double k    = kPhaseScale * resample_;
                        const int32_t f0  = static_cast<int32_t>(ch_[0].frq) + lfo;
                        const uint32_t f1 = ch_[1].frq * lfo_frq_;
                        // Деление - только на смене частоты: f1 меняет запись, f0 - отсчёт волны канала 2.
                        if (f0 > 0) {
                            if (f0 != lfo_f0_) {
                                lfo_f0_    = f0;
                                lfo_step0_ = static_cast<uint32_t>(k / f0 + 0.5);
                            }
                            ch_[0].phase += lfo_step0_;
                        }
                        if (f1 > 0) {
                            if (f1 != lfo_f1_) {
                                lfo_f1_    = f1;
                                lfo_step1_ = static_cast<uint32_t>(k / f1 + 0.5);
                            }
                            ch_[1].phase += lfo_step1_;
                        }
                    } else {
                        c.phase += c.delta;
                    }
                }
            }
            fade_l_[i] += fade_l_[i] > 0 ? -1 : fade_l_[i] < 0 ? 1 : 0;
            fade_r_[i] += fade_r_[i] > 0 ? -1 : fade_r_[i] < 0 ? 1 : 0;
            sl         += fade_l_[i];
            sr         += fade_r_[i];
        }
        // Общая громкость 1/128, отбрасывание к нулю - как у Ootake.
        l[j] = sl / 128;
        r[j] = sr / 128;
    }
}

uint32_t Huc6280::heard() const {
    uint32_t n = 0;
    for (const Channel& c : ch_) {
        n += c.on && (c.out_l | c.out_r) != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
