// SPDX-License-Identifier: MIT
#include "core/chips/multipcm.h"

#include <cmath>
#include <new>

#include "platform/compiler.h"

namespace soundsinth::chips {

namespace {

constexpr uint32_t kShift   = 12; // дробная часть адреса, громкостей, LFO
constexpr uint32_t kEgShift = 16;

// Время огибающей на 44100 Гц, мс, по коду скорости 0-63.
constexpr double kBaseTimes[64] = {0,       0,       0,      0,      6222.95, 4978.37, 4148.66, 3556.01, 3111.47, 2489.21, 2074.33, 1778.00, 1555.74,
                                   1244.63, 1037.19, 889.02, 777.87, 622.31,  518.59,  444.54,  388.93,  311.16,  259.32,  222.27,  194.47,  155.60,
                                   129.66,  111.16,  97.23,  77.82,  64.85,   55.60,   48.62,   38.91,   32.43,   27.80,   24.31,   19.46,   16.24,
                                   13.92,   12.15,   9.75,   8.12,   6.98,    6.08,    4.90,    4.08,    3.49,    3.04,    2.49,    2.13,    1.90,
                                   1.72,    1.41,    1.18,   1.04,   0.91,    0.73,    0.59,    0.50,    0.45,    0.45,    0.45,    0.45};
constexpr double kAr2Dr         = 14.32833;
// Времена огибающих - в миллисекундах на опорной частоте kRefRateHz.
constexpr double kRefRateHz = 44100.0;
constexpr double kTlRampMs  = 78.2; // перелив TL

constexpr float kLfoFreq[8] = {0.168f, 2.019f, 3.196f, 4.206f, 5.215f, 5.888f, 6.224f, 7.066f};   // Гц
constexpr float kPScale[8]  = {0.0f, 3.378f, 5.065f, 6.750f, 10.114f, 20.170f, 40.180f, 79.307f}; // центы
constexpr float kAScale[8]  = {0.0f, 0.4f, 0.8f, 1.5f, 3.0f, 6.0f, 12.0f, 24.0f};                 // дБ

// Номер голоса по номеру в порте 1; -1 - нет голоса.
constexpr int8_t kVal2Chan[32] = {0, 1, 2, 3, 4, 5, 6, -1, 7, 8, 9, 10, 11, 12, 13, -1, 14, 15, 16, 17, 18, 19, 20, -1, 21, 22, 23, 24, 25, 26, 27, -1};

// Треугольники LFO: высоты - от -127 до 127, громкости - от 0 до 255.
inline int32_t plfo_tri(uint32_t i) {
    return i < 64    ? static_cast<int32_t>(i * 2)
           : i < 128 ? 255 - static_cast<int32_t>(i * 2)
           : i < 192 ? 256 - static_cast<int32_t>(i * 2)
                     : static_cast<int32_t>(i * 2) - 511;
}
inline int32_t alfo_tri(uint32_t i) {
    return i < 128 ? 255 - static_cast<int32_t>(i * 2) : static_cast<int32_t>(i * 2) - 256;
}

inline uint32_t fix(float v) {
    return static_cast<uint32_t>(static_cast<float>(1u << kShift) * v);
}

} // namespace

void MultiPcm::init(uint32_t clock, RomRead rom, ReadFn masked) {
    new (this) MultiPcm();
    rom_    = rom;
    masked_ = masked;
    rate_   = static_cast<float>(static_cast<float>(clock) / 180.0);
    // Громкость и панорама: TL по -24/64 дБ на шаг, панорама по -3 дБ на шаг,
    // крайний шаг - тишина стороны; всё делится на 4.
    for (uint32_t i = 0; i < 128; i++) {
        const float db = static_cast<float>(i) * -24.0f / 64.0f;
        float tl       = static_cast<float>(std::pow(10.0, db / 20.0));
        tl             = static_cast<float>(tl / 4.0);
        tl_gain_[i]    = tl;
    }
    for (uint32_t p = 0; p < 16; p++) {
        float lp = 1.0f, rp = 1.0f;
        if (p == 8) {
            lp = rp = 0.0f;
        } else if ((p & 8u) != 0) {
            const uint32_t q = 0x10u - p;
            rp               = static_cast<float>(std::pow(10.0, static_cast<float>(q) * -12.0f / 4.0f / 20.0));
            if ((q & 7u) == 7) rp = 0.0f;
        } else if (p != 0) {
            lp = static_cast<float>(std::pow(10.0, static_cast<float>(p) * -12.0f / 4.0f / 20.0));
            if ((p & 7u) == 7) lp = 0.0f;
        }
        pan_gain_[p][0] = lp;
        pan_gain_[p][1] = rp;
    }
    for (uint32_t i = 4; i < 64; i++) {
        ar_step_[i] = static_cast<uint32_t>(static_cast<float>(0x400u << kEgShift) / (kBaseTimes[i] * kRefRateHz / 1000.0));
        dr_step_[i] = static_cast<uint32_t>(static_cast<float>(0x400u << kEgShift) / (kBaseTimes[i] * kAr2Dr * kRefRateHz / 1000.0));
    }
    ar_step_[0x3f] = 0x400u << kEgShift;
    tl_steps_[0]   = static_cast<int32_t>(-static_cast<float>(0x80u << kShift) / (kTlRampMs * kRefRateHz / 1000.0));
    tl_steps_[1]   = static_cast<int32_t>(static_cast<float>(0x80u << kShift) / (kTlRampMs * 2 * kRefRateHz / 1000.0));
    for (uint32_t i = 0; i < 0x400; i++) {
        const float db = static_cast<float>(-(96.0 - (96.0 * static_cast<float>(i) / static_cast<float>(0x400))));
        lin2exp_[i]    = static_cast<uint16_t>(static_cast<int32_t>(std::pow(10.0, db / 20.0) * static_cast<float>(1u << kShift)));
    }
    for (uint32_t s = 0; s < 8; s++) {
        for (int32_t i = -128; i < 128; i++) {
            const double v                             = static_cast<double>(kPScale[s] * static_cast<float>(i)) / 128.0;
            const uint32_t m                           = static_cast<uint32_t>(static_cast<float>(256) * std::pow(2.0, v / 1200.0));
            pscale_[s][static_cast<uint32_t>(i + 128)] = static_cast<int8_t>(static_cast<int32_t>(m) - 256);
        }
        for (uint32_t i = 0; i < 256; i++) {
            const double v   = static_cast<double>(-kAScale[s] * static_cast<float>(i)) / 256.0;
            const uint32_t m = static_cast<uint32_t>(static_cast<float>(256) * std::pow(10.0, v / 20.0));
            ascale_[s][i]    = static_cast<uint8_t>(256u - m);
        }
    }
}

MultiPcm::Sample MultiPcm::sample(uint32_t id) const {
    uint8_t b[12];
    for (uint32_t i = 0; i < 12; i++) {
        b[i] = rom_(id * 12u + i);
    }
    Sample s;
    s.start = (static_cast<uint32_t>(b[0]) << 16) | (static_cast<uint32_t>(b[1]) << 8) | b[2];
    s.loop  = (static_cast<uint32_t>(b[3]) << 8) | b[4];
    // Конец - 0x10000 - n, как у MAME по записям GEW7/GEW8 (VGMPlay 0.4 - на
    // отсчёт короче).
    s.end    = 0x10000u - ((static_cast<uint32_t>(b[5]) << 8) | b[6]);
    s.lfovib = b[7];
    s.dr1    = b[8] & 0x0fu;
    s.ar     = b[8] >> 4;
    s.dr2    = b[9] & 0x0fu;
    s.dl     = b[9] >> 4;
    s.rr     = b[10] & 0x0fu;
    s.krs    = b[10] >> 4;
    s.am     = b[11];
    return s;
}

void MultiPcm::eg_calc(Slot& s) const {
    int32_t octave = static_cast<int32_t>(octave_bits(s));
    if ((octave & 8) != 0) octave -= 16;
    const int32_t rate = s.smp.krs != 0x0f ? (octave + s.smp.krs) * 2 + ((s.regs[3] >> 3) & 1) : 0;
    auto get           = [&](const uint32_t* steps, uint32_t val) {
        if (val == 0) return static_cast<int32_t>(steps[0]);
        if (val == 0x0f) return static_cast<int32_t>(steps[0x3f]);
        int32_t r = static_cast<int32_t>(4 * val) + rate;
        r         = r > 0x3f ? 0x3f : r < 0 ? 0 : r;
        return static_cast<int32_t>(steps[r]);
    };
    s.ar  = get(ar_step_, s.smp.ar);
    s.d1r = get(dr_step_, s.smp.dr1);
    s.d2r = get(dr_step_, s.smp.dr2);
    s.rr  = get(dr_step_, s.smp.rr);
    s.dl  = 0x0f - s.smp.dl;
}

int32_t MultiPcm::eg_update(Slot& s) const {
    switch (s.state) {
        case kAttack:
            s.volume += s.ar;
            if (s.volume >= (0x3ff << kEgShift)) {
                s.state  = s.d1r >= (0x400 << kEgShift) ? kDecay2 : kDecay1;
                s.volume = 0x3ff << kEgShift;
            }
            break;
        case kDecay1:
            s.volume -= s.d1r;
            if (s.volume <= 0) s.volume = 0;
            // Как MAME gew.cpp и libvgm: уровень в шагах DL (по 64). При DL = 0
            // (dl 15) 1023 >> 6 = 15 - переход в D2 сразу; VGMPlay 0.4 сравнивал
            // с 960, и при D1R = 0 нота стояла на полном уровне до отпускания.
            if ((s.volume >> (kEgShift + 6)) <= s.dl) s.state = kDecay2;
            break;
        case kDecay2:
            s.volume -= s.d2r;
            if (s.volume <= 0) s.volume = 0;
            break;
        case kRelease:
            s.volume -= s.rr;
            if (s.volume <= 0) {
                s.volume  = 0;
                s.playing = false;
            }
            break;
    }
    return lin2exp_[s.volume >> kEgShift];
}

void MultiPcm::lfo_step(Lfo& lfo, uint32_t freq) const {
    const float step = static_cast<float>(static_cast<double>(kLfoFreq[freq]) * 256.0 / static_cast<double>(rate_));
    lfo.step         = static_cast<uint32_t>(static_cast<float>(1u << 8) * step);
}

// Выбор сэмпла (регистр 1) пишет регистры 6 и 7: глубина вызова - два.
// NOLINTNEXTLINE(misc-no-recursion)
void MultiPcm::write_slot(Slot& s, uint32_t reg, uint8_t data) {
    s.regs[reg] = data;
    switch (reg) {
        case 0:
            s.pan = (data >> 4) & 0x0fu;
            break;
        case 1: {
            const Sample smp = sample(sample_id(s));
            write_slot(s, 6, smp.lfovib);
            write_slot(s, 7, smp.am);
            break;
        }
        case 2:
        case 3: {
            const uint32_t oct   = octave_bits(s);
            const uint32_t index = ((s.regs[3] & 0x0fu) << 6) | (s.regs[2] >> 2);
            const float fcent    = static_cast<float>(static_cast<double>(rate_) * (1024.0 + static_cast<float>(index)) / 1024.0);
            uint32_t pitch       = static_cast<uint32_t>(static_cast<float>(1u << kShift) * fcent);
            if ((oct & 8u) != 0) {
                pitch >>= (16u - oct);
            } else {
                pitch <<= oct;
            }
            s.step = static_cast<uint32_t>(static_cast<float>(pitch) / rate_);
            break;
        }
        case 4:
            if ((data & 0x80u) != 0) {
                uint32_t id = sample_id(s);
                if (bank_ != 0 && id >= 0x100) id &= 0xffu;
                s.smp     = sample(id);
                s.playing = true;
                s.base    = s.smp.start;
                s.offset  = 0;
                s.prev    = 0;
                s.tl      = s.dst_tl << kShift;
                eg_calc(s);
                s.state  = kAttack;
                s.volume = 0;
                if (bank_ != 0 && s.base >= 0x100000u) s.base = (s.base & 0xfffffu) | bank_;
            } else if (s.playing) {
                if (s.smp.rr != 0x0f) {
                    s.state = kRelease;
                } else {
                    s.playing = false;
                }
            }
            break;
        case 5:
            s.dst_tl = (data >> 1) & 0x7fu;
            if ((data & 1u) == 0) {
                s.tl_step = (s.tl >> kShift) > s.dst_tl ? tl_steps_[0] : tl_steps_[1];
            } else {
                s.tl = s.dst_tl << kShift;
            }
            break;
        case 6:
        case 7:
            if (data != 0) {
                lfo_step(s.plfo, (s.regs[6] >> 3) & 7u);
                lfo_step(s.alfo, (s.regs[6] >> 3) & 7u);
                s.plfo.depth = s.regs[6] & 7u;
                s.alfo.depth = s.regs[7] & 7u;
            }
            break;
        default:
            break;
    }
}

void MultiPcm::write(uint8_t port, uint8_t data) {
    switch (port) {
        case 0:
            if (cur_ < 28) write_slot(slots_[cur_], address_, data);
            break;
        case 1: {
            const int8_t c = kVal2Chan[data & 0x1fu];
            cur_           = c < 0 ? 28u : static_cast<uint32_t>(c);
            break;
        }
        case 2:
            address_ = data > 7 ? 7u : data;
            break;
        default:
            break;
    }
}

void MultiPcm::bank(uint8_t which, uint16_t data) {
    if ((which & 1u) != 0) bank_l_ = static_cast<uint32_t>(data) << 16;
    if ((which & 2u) != 0) bank_r_ = static_cast<uint32_t>(data) << 16;
    bank_ = bank_r_ != 0 ? bank_r_ : bank_l_;
}

// Отсчёт звучащего слота с огибающей, до панорамы; шаг позиции, вибрато,
// тремоло и огибающая - на отсчёт вперёд.
SOUNDSINTH_ALWAYS_INLINE int32_t MultiPcm::slot_sample(Slot& s) {
    const uint32_t vol = (s.tl >> kShift) | (s.pan << 7);
    if (vol != s.vol_key) {
        const float tl = tl_gain_[vol & 0x7fu];
        s.pan_l        = static_cast<int32_t>(fix(pan_gain_[s.pan][0] * tl));
        s.pan_r        = static_cast<int32_t>(fix(pan_gain_[s.pan][1] * tl));
        s.vol_key      = vol;
    }
    const uint32_t adr    = s.offset >> kShift;
    uint32_t step         = s.step;
    const int32_t csample = static_cast<int8_t>(masked_(rom_.ctx, s.base + adr)) * 256;
    const int32_t fpart   = static_cast<int32_t>(s.offset & ((1u << kShift) - 1u));
    int32_t smp           = (csample * fpart + s.prev * ((1 << kShift) - fpart)) >> kShift;
    if ((s.regs[6] & 7u) != 0) {
        // Вибрато: множитель в 1/256, умножение в 32 разрядах без знака.
        s.plfo.phase    = static_cast<uint16_t>(s.plfo.phase + s.plfo.step);
        const int32_t p = 256 + pscale_[s.plfo.depth][static_cast<uint32_t>(plfo_tri((s.plfo.phase >> 8) & 0xffu) + 128)];
        step            = (step * static_cast<uint32_t>(p << (kShift - 8))) >> kShift;
    }
    s.offset += step;
    // Счётчик адреса переносится с перелётом (MAME, libvgm); петля не короче
    // нуля - как раньше, в начало петли.
    if (s.offset >= (s.smp.end << kShift)) {
        if (s.smp.loop < s.smp.end) s.offset -= (s.smp.end - s.smp.loop) << kShift;
        if (s.offset >= (s.smp.end << kShift)) s.offset = s.smp.loop << kShift;
    }
    if ((adr ^ (s.offset >> kShift)) != 0) s.prev = csample;
    if ((s.tl >> kShift) != s.dst_tl) s.tl += static_cast<uint32_t>(s.tl_step);
    if ((s.regs[7] & 7u) != 0) {
        s.alfo.phase    = static_cast<uint16_t>(s.alfo.phase + s.alfo.step);
        const int32_t a = 256 - ascale_[s.alfo.depth][static_cast<uint32_t>(alfo_tri((s.alfo.phase >> 8) & 0xffu))];
        smp             = (smp * (a << (kShift - 8))) >> kShift;
    }
    return (smp * eg_update(s)) >> 10;
}

void MultiPcm::generate(int32_t* l, int32_t* r, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        int32_t sl = 0, sr = 0;
        for (Slot& s : slots_) {
            if (!s.playing) continue;
            const int32_t smp  = slot_sample(s);
            sl                += (s.pan_l * smp) >> kShift;
            sr                += (s.pan_r * smp) >> kShift;
        }
        l[i] = sl;
        r[i] = sr;
    }
}

uint32_t MultiPcm::heard() const {
    uint32_t n = 0;
    for (const Slot& s : slots_) {
        n += s.playing ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
