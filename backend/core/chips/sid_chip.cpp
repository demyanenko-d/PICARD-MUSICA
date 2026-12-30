// SPDX-License-Identifier: MIT
#include "core/chips/sid_chip.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <new>

#include "platform/compiler.h"
#include "platform/hot_path.h"

namespace soundsinth::chips {

namespace {

#include "core/chips/sid_analog.inc"

constexpr int32_t kWaveFull = 32760; // уровень ЦАП волны 0xFFF
constexpr int32_t kEnvFull  = 2040;  // и огибающей 0xFF
constexpr float kPi         = 3.14159265f;
// Полный размах голоса в шкале аналоговой части - 1.
constexpr float kVoiceUnit = 1.0f / (static_cast<float>(kWaveFull) * kEnvFull * SidChip::kStep);
constexpr float kOut8580   = 8000.0f;
constexpr float kOut6581   = 9500.0f; // на вольт
// 6581: голос на входах сумматора и микшера, В: покой и размах.
constexpr float kVoiceRest = 5.0f;
constexpr float kVoiceSpan = 1.5f;
constexpr float kPart[7]   = {0, 1.0f, 1.0f / 2, 1.0f / 3, 1.0f / 4, 1.0f / 5, 1.0f / 6};
constexpr float kMixEmpty  = 4.54f; // микшер без входов - рабочая точка
constexpr float kLimitU    = 0.05f; // конденсатор интегратора: отступ от краёв таблицы, В
// 8580: постоянная составляющая голоса (тихая цифра D418) и доля выходов
// фильтра в микшере.
constexpr float kRest8580 = -0.027f;
constexpr float kMix8580  = 1.09f;
// Волна 0: через сколько шагов вход ЦАП начинает терять разряды; TEST:
// через сколько тактов регистр шума полон единиц.
constexpr uint32_t kFade6581 = 45000, kFade8580 = 1100000;
constexpr uint32_t kFill6581 = 100000, kFill8580 = 1500000;
// Шагов без выбранного режима, после которых фильтр не считается.
constexpr uint32_t kFilterIdle = 4096;

// Значение таблицы в месте x.
inline float look(const int16_t* t, float x) {
    const auto i  = static_cast<uint32_t>(static_cast<int32_t>(x));
    const float a = t[i];
    return (a + (static_cast<float>(t[i + 1u]) - a) * (x - static_cast<float>(i))) * kTableVolt;
}
// Без проверки errno: x не отрицателен.
inline float root(float x) {
#if defined(__arm__)
    float y;
    __asm__("vsqrt.f32 %0, %1" : "=t"(y) : "t"(x));
    return y;
#else
    return std::sqrt(x);
#endif
}
inline float square(float x) {
    return x * x;
}
inline float clamp(float x, float lo, float hi) {
#if defined(__arm__)
    return __builtin_fminf(__builtin_fmaxf(x, lo), hi); // две команды вместо сравнений
#else
    return std::min(std::max(x, lo), hi);
#endif
}
// Ток управляемого транзистора за шаг: y - затвор минус узел, со сдвигом
// kYMax. От слабого до сильного открытия - таблица, дальше квадрат.
SOUNDSINTH_ALWAYS_INLINE float vcr(float y) {
    const auto i = static_cast<uint32_t>(static_cast<int32_t>(y * static_cast<float>(kYStep)));
    if (SOUNDSINTH_UNLIKELY(i >= std::size(kEkv))) return y < 0 ? 0.0f : square(y - kYMax) * kYSquare;
    return kEkv[i][0] + kEkv[i][1] * y;
}

// Веса разрядов лестницы R-2R из n звеньев: вклад разряда в напряжение
// выхода, остальные разряды на земле. ratio - 2R / R; без оконечного
// резистора (6581) младшие разряды теряют вес.
void ladder(double* w, uint32_t n, double ratio, bool terminated) {
    double sum = 0;
    for (uint32_t bit = 0; bit < n; ++bit) {
        double r = terminated ? ratio : 1e12; // сопротивление хвоста ниже звена
        for (uint32_t i = 0; i < bit; ++i) {
            r = 1.0 + ratio * r / (ratio + r);
        }
        double v = r / (ratio + r);
        r        = ratio * r / (ratio + r);
        for (uint32_t i = bit + 1; i < n; ++i) {
            r += 1.0;
            v *= ratio / (ratio + r);
            r  = ratio * r / (ratio + r);
        }
        w[bit]  = v;
        sum    += v;
    }
    for (uint32_t i = 0; i < n; ++i) {
        w[i] /= sum;
    }
}

int16_t level(const double* w, uint32_t bits, int32_t full) {
    double s = 0;
    for (uint32_t i = 0; (bits >> i) != 0; ++i) {
        if ((bits >> i & 1u) != 0) s += w[i];
    }
    return static_cast<int16_t>(std::lround(s * full));
}

} // namespace

void SidChip::init(uint32_t clock, Model model, const Place& place, Curves* curves, SidMixes* mixes) {
    new (this) SidChip();
    curves_ = curves;
    mixes_  = mixes;
    if (curves != nullptr) {
        *curves      = {};
        curves->gate = -1;
    }
    model_       = model;
    clock_       = clock;
    place_       = place;
    place_.gain *= model == Model::Mos6581 ? kOut6581 : kOut8580;

    const bool old = model == Model::Mos6581;
    double w[12];
    ladder(w, 12, old ? 2.2 : 2.0, !old);
    for (uint32_t i = 0; i < 64; ++i) {
        dac_[0][i] = level(w, i << 6, kWaveFull);
        dac_[1][i] = level(w, i, kWaveFull);
    }
    ladder(w, 8, old ? 2.2 : 2.0, !old);
    for (uint32_t i = 0; i < 256; ++i) {
        env_[i] = level(w, i, kEnvFull);
    }
    zero_ = dac(old ? 0x400 : 0x9e0);
    for (Stage& g : stage_) {
        g.u    = kShift;
        g.node = kNode[static_cast<uint32_t>(kShift * kNodeStep)][0] + kNode[static_cast<uint32_t>(kShift * kNodeStep)][1] * kShift;
    }
    set_filter();
}

// Срез и резонанс по регистрам.
void SidChip::set_filter() {
    if (model_ == Model::Mos6581) {
        const float x = static_cast<float>(cutoff_) * (static_cast<float>(std::size(kCutoffGate) - 1u) / 2048.0f);
        const auto i  = static_cast<uint32_t>(x);
        gate_         = kCutoffGate[i] + (kCutoffGate[i + 1u] - kCutoffGate[i]) * (x - static_cast<float>(i));
        return;
    }
    // Почти прямая; 1/Q - средние по записям чипов.
    static constexpr float kDamp[16] = {1.51f, 1.39f, 1.27f, 1.17f, 1.08f, 0.99f, 0.91f, 0.83f, 0.76f, 0.69f, 0.64f, 0.58f, 0.54f, 0.49f, 0.45f, 0.42f};
    const float fc                   = 6.3f * static_cast<float>(cutoff_) + 5.0f;
    w0_                              = 2.0f * std::sin(kPi * fc * static_cast<float>(kStep) / static_cast<float>(clock_));
    damp_                            = kDamp[reson_ >> 4];
}

void SidChip::write(uint8_t reg, uint8_t v) {
    if (reg < 7u * kVoices) {
        const uint32_t n = reg / 7u;
        Voice& o         = v_[n];
        switch (reg % 7u) {
            case 0:
                o.osc.freq = (o.osc.freq & 0xff00u) | v;
                break;
            case 1:
                o.osc.freq = (o.osc.freq & 0x00ffu) | static_cast<uint32_t>(v) << 8;
                break;
            case 2:
                o.osc.pw = (o.osc.pw & 0xf00u) | v;
                break;
            case 3:
                o.osc.pw = (o.osc.pw & 0x0ffu) | (v & 15u) << 8;
                break;
            case 4: {
                const uint8_t was = o.osc.ctrl;
                o.cut             = nullptr; // таблица - прежнего сочетания
                o.level           = nullptr;
                if ((v & 0xf0u) == 0 && (was & 0xf0u) != 0) {
                    o.held = static_cast<uint16_t>(wave(o, v_[(n + 2u) % kVoices].osc.acc));
                    o.fade = old() ? kFade6581 : kFade8580;
                }
                o.osc.ctrl = v;
                if (((was ^ v) & kSidGate) != 0) o.env.gate((v & kSidGate) != 0);
                if ((v & kSidTest) != 0) {
                    o.osc.acc = 0;
                    if ((was & kSidTest) == 0) o.test_from = now_;
                } else if ((was & kSidTest) != 0) {
                    if (now_ - o.test_from >= (old() ? kFill6581 : kFill8580)) o.osc.noise = 0x7fffff;
                    o.osc.shift(true);
                }
                if (o.env.silent() == false) o.quiet = false;
                break;
            }
            case 5:
                o.env.set_ad(v);
                return;
            default:
                o.env.set_sr(v);
                return;
        }
        o.inc = (o.osc.ctrl & kSidTest) != 0 ? 0 : o.osc.freq;
        return;
    }
    switch (reg) {
        case 0x15:
            cutoff_ = static_cast<uint16_t>((cutoff_ & 0x7f8u) | (v & 7u));
            break;
        case 0x16:
            cutoff_ = static_cast<uint16_t>((cutoff_ & 7u) | v << 3);
            break;
        case 0x17:
            reson_ = v;
            break;
        case 0x18:
            mode_ = v;
            return;
        default:
            return;
    }
    set_filter();
}

// Выход волны голоса, 12 разрядов; ring - фаза источника кольца.
SOUNDSINTH_HOT_SWAP("sid")
SOUNDSINTH_NOINLINE uint32_t SidChip::wave(Voice& o, uint32_t ring) {
    if ((o.osc.ctrl & 0xf0u) == 0) return o.held;
    uint32_t out = o.osc.simple(ring);
    if (out != 0 && mixed_wave(o.osc.ctrl)) {
        out =
            o.cut != nullptr ? out & (static_cast<uint32_t>(o.cut[(o.osc.ctrl & kSidSaw) != 0 ? o.osc.acc >> 12 : out]) << 4 | 15u) : o.osc.mixed(ring, old());
    }
    // У 6581 линия старшего разряда пилы - прямо на сумматоре: прижатая
    // другой волной сбрасывает его.
    if (old() && (o.osc.ctrl & kSidSaw) != 0 && (o.osc.ctrl & 0xd0u) != 0 && (out & 0x800u) == 0) o.osc.acc &= ~SidOsc::kMsb;
    return out;
}

// Уровень ЦАП волны.
SOUNDSINTH_HOT_SWAP("sid")
SOUNDSINTH_NOINLINE int32_t SidChip::tone(Voice& o, uint32_t ring) {
    return o.level != nullptr ? o.level[o.osc.simple(ring) / 2] : dac(wave(o, ring));
}

// Такт фазы голоса; итог - разряды, которые поднялись.
SOUNDSINTH_HOT_SWAP("sid")
uint32_t SidChip::phase(Voice& o, uint32_t ring) {
    const uint32_t was  = o.osc.acc;
    o.osc.acc           = (was + o.inc) & SidOsc::kMask;
    const uint32_t rise = ~was & o.osc.acc;
    if ((rise & SidOsc::kClock) != 0) {
        if (o.osc.ctrl > (kSidNoise | 0x0fu)) o.osc.write_back(wave(o, ring));
        o.osc.shift(false);
    }
    return rise;
}

// n тактов по одному.
SOUNDSINTH_HOT_SWAP("sid")
void SidChip::cycles(uint32_t n) {
    Voice* const last = v_ + kVoices;
    uint32_t hiss[kVoices]; // выход шума меняется только со сдвигом регистра
    for (uint32_t v = 0; v < kVoices; ++v) {
        hiss[v] = v_[v].osc.noise_out();
    }
    for (; n != 0; --n) {
        uint32_t rises = 0; // разряд на голос: поднялся старший разряд фазы
        uint32_t bit   = 1;
        for (Voice *o = v_, *from = last - 1; o != last; from = o++, bit <<= 1) {
            const uint32_t to = o->osc.acc + o->inc, rise = ~o->osc.acc & to;
            if (SOUNDSINTH_UNLIKELY((rise & SidOsc::kClock) != 0)) {
                phase(*o, from->osc.acc);
                hiss[o - v_] = o->osc.noise_out();
            } else {
                o->osc.acc = to & SidOsc::kMask;
            }
            if ((rise & SidOsc::kMsb) != 0) rises |= bit;
            o->env.advance(1);
        }
        // Источник, который сам сброшен в этом такте, приёмник не сбрасывает.
        for (uint32_t v = 0; rises >> v != 0; ++v) {
            Voice& to = v_[v == 2 ? 0 : v + 1u];
            if ((rises >> v & 1u) == 0 || (to.osc.ctrl & kSidSync) == 0) continue;
            if ((v_[v].osc.ctrl & kSidSync) != 0 && (rises >> (v == 0 ? 2 : v - 1u) & 1u) != 0) continue;
            to.osc.acc = 0;
        }
        for (Voice *o = v_, *from = last - 1; o != last; from = o++) {
            if (o->quiet) continue;
            o->sum += (o->osc.ctrl & 0xf0u) == kSidNoise ? dac(hiss[o - v_]) : tone(*o, from->osc.acc);
        }
        vol_ += mode_ & 15u;
        if ((++now_ & (kStep - 1u)) == 0) finish();
    }
}

// Смены старшего разряда фазы голоса за n шагов: по ним сбрасывается и
// переворачивается следующий голос. from - смены источника этого голоса.
SOUNDSINTH_HOT_SWAP("sid")
void SidChip::edges(uint32_t v, uint32_t n) {
    const Voice& o     = v_[v];
    const Edges& from  = edges_[(v + 2u) % kVoices];
    Edges& e           = edges_[v];
    const uint32_t end = n * kStep;
    uint32_t a = o.osc.acc, t = 0, i = 0;
    bool high = (a & SidOsc::kMsb) != 0;
    e.high    = high;
    e.n       = 0;
    for (;;) {
        const uint32_t own = o.inc == 0 ? ~0u : t + ((high ? SidOsc::kMask + 1u : SidOsc::kMsb) - a + o.inc - 1u) / o.inc;
        uint32_t reset     = ~0u;
        if ((o.osc.ctrl & kSidSync) != 0) {
            while (i < from.n && !from.rises(i)) {
                ++i;
            }
            if (i < from.n) reset = from.at[i];
        }
        const uint32_t at = std::min(own, reset);
        if (at > end) return;
        // Подъём в такте сброса не виден: фаза уже 0.
        a = reset == at ? 0 : (a + o.inc * (at - t)) & SidOsc::kMask;
        t = at;
        if (reset == at) ++i;
        if (reset == at && !high) continue;
        high = !high && reset != at;
        e.turn(at);
    }
}

// Фаза голоса, которого не слышно, через n шагов.
SOUNDSINTH_HOT_SWAP("sid")
void SidChip::pass(uint32_t v, uint32_t n) {
    Voice& o          = v_[v];
    const Edges& from = edges_[(v + 2u) % kVoices];
    uint32_t left     = n * kStep;
    if ((o.osc.ctrl & kSidSync) != 0) {
        for (uint32_t i = 0; i < from.n; ++i) {
            if (!from.rises(i)) continue;
            const uint32_t at = from.at[i];
            o.osc.run(o.inc, at - (n * kStep - left));
            o.osc.acc = 0;
            left      = n * kStep - at;
        }
    }
    o.osc.run(o.inc, left);
    if (o.env.steady() >= n * kStep) {
        o.env.skip(n * kStep);
    } else {
        o.env.advance(static_cast<int32_t>(n * kStep));
    }
}

// Шаг голоса по такту: средний уровень ЦАП. t - такт начала шага в блоке, i -
// ближайшая смена источника, high - его старший разряд.
SOUNDSINTH_HOT_SWAP("sid")
float SidChip::step(Voice& o, const Edges& src, uint32_t t, uint32_t turns, uint32_t& i, bool& high, Edges* own) {
    int32_t sum = 0;
    for (uint32_t c = 0; c < kStep; ++c) {
        bool rose = (phase(o, high ? SidOsc::kMsb : 0) & SidOsc::kMsb) != 0;
        ++t;
        while (i < turns && src.at[i] == t) {
            high = !high;
            ++i;
            if (high && (o.osc.ctrl & kSidSync) != 0) {
                o.osc.acc = 0;
                rose      = false;
            }
        }
        sum += tone(o, high ? SidOsc::kMsb : 0);
        if (own == nullptr) continue;
        // Подъём виден приёмнику, даже если волна тут же прижала разряд.
        if (rose) own->turn(t);
        if (own->ends_high() && (o.osc.acc & SidOsc::kMsb) == 0) own->turn(t);
    }
    return static_cast<float>(sum) * (1.0f / kStep);
}

// Сочетание волн без готовой таблицы, n шагов.
SOUNDSINTH_COLD SOUNDSINTH_NOINLINE void SidChip::mixed(const Voice& o, uint32_t ring, uint32_t n, float* y, const float (&c)[3]) const {
    SidOsc w = o.osc;
    for (uint32_t i = 0; i < n; ++i) {
        int32_t sum = 0;
        for (uint32_t t = 0; t < kStep; ++t) {
            w.acc  = (w.acc + o.inc) & SidOsc::kMask;
            sum   += dac(w.mixed(ring, old()));
        }
        const float x  = static_cast<float>(sum) * (1.0f / kStep);
        y[i]          += c[0] + x * (c[1] + c[2] * x);
    }
}

// Голос за n шагов в шину y. Ровные участки - циклом на вид волны; шаг, в
// котором волна рвётся, - по такту.
SOUNDSINTH_HOT_SWAP("sid")
void SidChip::voice(uint32_t v, uint32_t n, float* y, Edges* own) {
    Voice& o             = v_[v];
    SidOsc& w            = o.osc;
    const uint32_t kind  = w.ctrl >> 4;
    const uint32_t inc   = o.inc;
    const bool pulse     = (kind & 4u) != 0;
    const bool mix       = (kind & (kind - 1u)) != 0;
    const bool ramp      = (kind & 2u) != 0;
    const bool noise     = (kind & 8u) != 0;
    const bool ring      = (kind & 3u) == 1u && (w.ctrl & kSidRing) != 0;
    const bool pull      = old() && mix && ramp; // выход волны прижимает фазу
    const Edges& src     = edges_[(v + 2u) % kVoices];
    const uint32_t turns = ring || (w.ctrl & kSidSync) != 0 ? src.n : 0;
    const uint32_t end   = n * kStep;
    const uint32_t hop   = inc * kStep;
    // Разрывы реже шага: у меандра - обе его части длиннее.
    const bool one = kind == 8u || (kind == 4u && hop < w.pw << 12 && hop < (0x1000u - w.pw) << 12);
    bool high      = src.high;
    uint32_t i = 0, t = 0;
    uint32_t hiss = noise ? w.noise_out() : 0; // меняется со сдвигом регистра
    while (t < end) {
        o.env.advance(kStep);
        // Уровень ЦАП x на входе шины: c0 + c1 * x + c2 * x * x. У 6581 -
        // квадрат напряжения от затвора, у 8580 - прямая.
        const float env = static_cast<float>(env_[o.env.level()]) * (1.0f / (static_cast<float>(kWaveFull) * kEnvFull));
        const float b   = old() ? -kVoiceSpan * env : env;
        const float a   = (old() ? kGate - kVoiceRest : 0.0f) - b * static_cast<float>(zero_);
        const float c0 = old() ? a * a : a, c1 = old() ? 2.0f * a * b : b, c2 = old() ? b * b : 0.0f;
        auto level = [c0, c1, c2](float x) { return c0 + x * (c1 + c2 * x); };
        // Такт ближайшего разрыва; до него - целые шаги.
        const bool up = pulse && (w.acc >> 12) >= w.pw;
        uint32_t brk  = ~0u;
        if (inc != 0 && kind != 0) {
            if (noise) {
                brk = ((SidOsc::kClock - 1u - w.acc) & 0xfffffu) + 1u;
            } else if (pulse && !up) {
                brk = (w.pw << 12) - w.acc;
            } else if (pulse || ramp) {
                brk = SidOsc::kMask + 1u - w.acc;
            }
            if (pull) brk = w.acc < SidOsc::kMsb ? std::min(brk, SidOsc::kMsb - w.acc) : 1u;
            if (noise && mix) brk = 1;
            if (brk != ~0u) brk = (brk + inc - 1u) / inc;
        }
        const uint32_t rift = brk;
        if (i < turns) brk = std::min<uint32_t>(brk, src.at[i] - t);
        uint32_t run = std::min({(end - t) / kStep, o.env.steady() / kStep + 1u, (brk - 1u) / kStep});
        if (kind == 0 && o.fade != 0) run = std::min(run, o.fade);
        // Шаг с одним разрывом меандра или шума - два уровня по их тактам.
        if (run == 0 && one && (i >= turns || src.at[i] > t + kStep)) {
            const uint32_t was = noise ? hiss : up ? 0xfffu : 0u;
            w.run(inc, kStep);
            if (noise) hiss = w.noise_out();
            const uint32_t now  = noise ? hiss : up ? 0u : 0xfffu;
            const int32_t sum   = dac(was) * static_cast<int32_t>(rift - 1u) + dac(now) * static_cast<int32_t>(kStep + 1u - rift);
            *y++               += level(static_cast<float>(sum) * (1.0f / kStep));
            t                  += kStep;
            continue;
        }
        if (run == 0) {
            *y++ += level(step(o, src, t, turns, i, high, own));
            if (noise) hiss = w.noise_out();
            t += kStep;
            continue;
        }
        float* const to = y + run;
        uint32_t p      = w.acc + inc * 5u / 2u; // середина шага: такты 1..4
        if (inc == 0 || kind == 0 || noise || (pulse && (!mix || !up))) {
            // Уровень на весь участок.
            const uint32_t out = kind == 0 || inc == 0 ? wave(o, high ? SidOsc::kMsb : 0) : noise ? hiss : up ? 0xfffu : 0u;
            if (own != nullptr && own->ends_high() && (w.acc & SidOsc::kMsb) == 0) own->turn(t + 1u);
            const float q = level(static_cast<float>(dac(out)));
            for (; to - y >= 4; y += 4) {
                y[0] += q;
                y[1] += q;
                y[2] += q;
                y[3] += q;
            }
            for (; y != to; ++y) {
                *y += q;
            }
        } else if (o.level != nullptr) {
            // Разрывов много: среднее по тактам. Фаза - в старших разрядах
            // слова: переворот и половина входа - без масок.
            const int16_t* const lift = o.level;
            const uint32_t hop32      = inc << 8;
            uint32_t q                = (w.acc << 8) ^ (ring && !high ? 0x80000000u : 0u);
            auto at = [lift](uint32_t s) { return static_cast<int32_t>(lift[(s ^ static_cast<uint32_t>(static_cast<int32_t>(s) >> 31)) >> 20]); };
            for (; y != to; ++y) {
                int32_t sum  = at(q += hop32);
                sum         += at(q += hop32);
                sum         += at(q += hop32);
                sum         += at(q += hop32);
                *y          += level(static_cast<float>(sum) * (1.0f / kStep));
            }
        } else if (mix && o.cut == nullptr) {
            const float c[3] = {c0, c1, c2};
            mixed(o, high ? SidOsc::kMsb : 0, run, y, c);
            y = to;
        } else if (mix) {
            // Разрывов много: среднее по тактам.
            const uint32_t flip = ring && !high ? SidOsc::kMsb : 0;
            p                   = w.acc;
            for (; y != to; ++y) {
                int32_t sum = 0;
                for (uint32_t c = 0; c < kStep; ++c) {
                    p                += inc;
                    const uint32_t x  = ramp ? p >> 12 & 0xfffu : SidOsc::triangle(p, flip);
                    const uint32_t out = kind == 3u || kind == 7u ? x & p >> 11 & 0xffeu : x; // с пилой треугольник не переворачивается
                    sum += dac(out & (static_cast<uint32_t>(o.cut[x]) << 4 | 15u));
                }
                *y += level(static_cast<float>(sum) * (1.0f / kStep));
            }
        } else if (!old()) {
            // ЦАП 8580 ровный: уровень - 8 * w.
            const float k       = c1 * 8.0f;
            const uint32_t flip = ring && !high ? SidOsc::kMsb : 0;
            if (ramp) {
                for (; y != to; ++y, p += hop) {
                    *y += c0 + k * static_cast<float>(static_cast<int32_t>(p >> 12));
                }
            } else {
                for (; y != to; ++y, p += hop) {
                    *y += c0 + k * static_cast<float>(static_cast<int32_t>(SidOsc::triangle(p, flip)));
                }
            }
        } else if (ramp) {
            for (; y != to; ++y, p += hop) {
                *y += level(static_cast<float>(dac(p >> 12)));
            }
        } else {
            const uint32_t flip = ring && !high ? SidOsc::kMsb : 0;
            for (; y != to; ++y, p += hop) {
                *y += level(static_cast<float>(dac(SidOsc::triangle(p, flip))));
            }
        }
        w.run(inc, run * kStep);
        o.env.skip((run - 1u) * kStep);
        t += run * kStep;
        if (kind == 0 && o.fade != 0) {
            o.fade -= run - 1u;
            fade(o);
        }
    }
}

// n целых шагов, не больше kBlock.
SOUNDSINTH_HOT_SWAP("sid")
void SidChip::block(uint32_t n) {
    for (Voice& o : v_) {
        find_cut(o);
    }
    // Фаза источника под TEST стоит на нуле: ни сбросов, ни переворотов.
    bool synced[kVoices];
    bool slow = true;
    for (uint32_t v = 0; v < kVoices; ++v) {
        synced[v]  = (v_[v].osc.ctrl & kSidSync) != 0 && (v_[(v + 2u) % kVoices].osc.ctrl & kSidTest) == 0;
        slow      &= synced[v];
    }
    bool pulled[kVoices];
    for (uint32_t v = 0; v < kVoices; ++v) {
        const uint32_t ctrl = v_[v].osc.ctrl, next = v_[(v + 1u) % kVoices].osc.ctrl;
        lead_[v] = (ctrl & kSidTest) == 0 && ((next & kSidSync) != 0 || (next & (kSidRing | kSidTri)) == (kSidRing | kSidTri));
        // Источник, чья фаза зависит от выхода волны: смены разряда пишет voice().
        pulled[v]       = lead_[v] && old() && (ctrl & kSidSaw) != 0 && (ctrl & 0xd0u) != 0;
        slow           |= pulled[v] && !heard_out(v);
        edges_[v].n     = 0;
        edges_[v].high  = (v_[v].osc.acc & SidOsc::kMsb) != 0;
    }
    if (slow) {
        cycles(n * kStep);
        return;
    }
    // Источник раньше приёмника: с голоса, которого никто не сбрасывает.
    uint32_t first = 0;
    while (synced[first]) {
        ++first;
    }
    // Голос, которого не слышно, - постоянный уровень.
    float in[kBlock], direct[kBlock];
    const float rest = old() ? (kGate - kVoiceRest) * (kGate - kVoiceRest) : 0.0f;
    float base[2]    = {0, 0};
    flat_            = true;
    for (uint32_t v = 0; v < kVoices; ++v) {
        const bool filtered = (reson_ >> v & 1u) != 0;
        if (!heard_out(v)) continue;
        if (v_[v].quiet && !pulled[v]) {
            base[filtered ? 0 : 1] += rest;
        } else if (filtered) {
            flat_ = false;
        }
        if (!filtered && !old()) base[1] += kRest8580;
    }
    for (uint32_t i = 0; i < n; ++i) {
        in[i]     = base[0];
        direct[i] = base[1];
    }
    for (uint32_t k = 0; k < kVoices; ++k) {
        const uint32_t v = (first + k) % kVoices;
        if (pulled[v]) {
            voice(v, n, (reson_ >> v & 1u) != 0 ? in : direct, &edges_[v]);
        } else if (lead_[v]) {
            edges(v, n);
        }
    }
    for (uint32_t v = 0; v < kVoices; ++v) {
        if (pulled[v]) {
            // Посчитан раньше приёмника.
        } else if (v_[v].quiet || !heard_out(v)) {
            pass(v, n);
        } else {
            voice(v, n, (reson_ >> v & 1u) != 0 ? in : direct, nullptr);
        }
        if (v_[v].env.silent()) v_[v].quiet = true;
    }
    now_ += n * kStep;
    analog(in, direct, n, (mode_ & 15u) * kStep);
}

// Вход ЦАП волны 0 теряет разряды по одному.
SOUNDSINTH_NOINLINE void SidChip::fade(Voice& o) {
    if (o.fade == 0) return;
    --o.fade;
    if (o.fade != 0) return;
    o.held &= o.held >> 1;
    o.fade  = (old() ? kFade6581 : kFade8580) / 16u;
}

// Отрезок [x0, x0 + dx] кривой: прямая через края, поднятая на среднюю
// ошибку - 2/3 ошибки в середине. Без подъёма кривая смещена в одну сторону,
// и срез уходит. y - начало, середина, конец.
template <class L>
inline void chord(L& to, float x0, float dx, const float (&y)[3]) {
    to.b = (y[2] - y[0]) / dx;
    to.a = y[0] + (y[1] - (y[0] + y[2]) * 0.5f) * (2.0f / 3.0f) - to.b * x0;
}

// Отрезок ещё не посчитан; целым числом - без сравнения во FPU.
SOUNDSINTH_ALWAYS_INLINE bool empty(const SidChip::Line& l) {
    uint32_t bits;
    std::memcpy(&bits, &l.a, sizeof(bits));
    return bits == 0;
}

// Отрезок i таблицы входа интегратора.
SOUNDSINTH_COLD SOUNDSINTH_NOINLINE void SidChip::fill(uint32_t i) {
    constexpr float kDx = 1.0f / kVoltStep;
    const float x       = static_cast<float>(i) * kDx;
    float gate[3], in[3], back[3];
    for (uint32_t k = 0; k < 3; ++k) {
        const float v  = x + static_cast<float>(k) * (0.5f * kDx);
        const float qi = square(kGate - v);
        gate[k]        = kGate - kThreshold - root((gate_ + qi) * 0.5f) + kYMax + kShift;
        in[k]          = kSnake * qi + vcr(gate[k] - kShift - v);
        back[k]        = square(kGate - look(kResTable[reson_ >> 4], std::min(qi * kQStep, 127.99f)));
    }
    chord(curves_->drive[i].gate, x, kDx, gate);
    chord(curves_->drive[i].in, x, kDx, in);
    chord(curves_->drive[i].back, x, kDx, back);
}

SOUNDSINTH_ALWAYS_INLINE const SidChip::Drive& SidChip::drive(float v) {
    const auto i   = static_cast<uint32_t>(static_cast<int32_t>(v * static_cast<float>(kVoltStep)));
    const Drive& d = curves_->drive[i];
    if (SOUNDSINTH_UNLIKELY(empty(d.gate))) fill(i);
    return d;
}

// Регистры сменились - кривые заново.
SOUNDSINTH_COLD SOUNDSINTH_NOINLINE void SidChip::renew(uint32_t ins) {
    Curves& c = *curves_;
    if (c.gate != gate_ || c.res != reson_ >> 4) {
        c.gate = gate_;
        c.res  = reson_ >> 4;
        for (Drive& d : c.drive) {
            d.gate.a = 0;
        }
    }
    if (c.sum_ins == ins) return;
    c.sum_ins              = static_cast<uint8_t>(ins);
    const int16_t* const t = kSumTable[ins - kSumMin];
    for (uint32_t i = 0; i < kLines; ++i) {
        c.sum[i].b = static_cast<float>(t[i + 1u] - t[i]) * kTableVolt;
        c.sum[i].a = static_cast<float>(t[i]) * kTableVolt - c.sum[i].b * static_cast<float>(i);
    }
}

// Выход громкости vol по входу микшера x, отрезков таблицы.
inline float loudness(uint32_t directs, uint32_t vol, float x) {
    return look(kVolTable[vol], square(kGate - look(kMixTable[directs - 1u], std::min(x, 127.99f))) * kQStep);
}

// То же при громкости, сменившейся внутри шага: vol - сумма за его такты.
SOUNDSINTH_NOINLINE float between(uint32_t directs, uint32_t vol, float x) {
    constexpr uint32_t kStep = SidChip::kStep;
    const float more         = static_cast<float>(vol % kStep) * (1.0f / kStep);
    return loudness(directs, vol / kStep, x) * (1.0f - more) + loudness(directs, vol / kStep + 1u, x) * more;
}

SOUNDSINTH_COLD SOUNDSINTH_NOINLINE void SidChip::fill_loud(uint32_t i) {
    Curves& c        = *curves_;
    const auto x     = static_cast<float>(i);
    const float y[3] = {loudness(c.loud_ins, c.loud_vol, x), loudness(c.loud_ins, c.loud_vol, x + 0.5f), loudness(c.loud_ins, c.loud_vol, x + 1.0f)};
    chord(c.loud[i], x, 1.0f, y);
    // Усиление места на шине - сразу в кривой.
    c.loud[i].a *= place_.gain;
    c.loud[i].b *= place_.gain;
}

// Интегратор 6581: ток змеевика и управляемого транзистора в конденсатор.
SOUNDSINTH_ALWAYS_INLINE void SidChip::Stage::feed(const Drive& d, float vi) {
    u            += kSnake * square(kGate + kShift - node) + vcr(d.gate.at(vi) - node) - d.in.at(vi);
    u             = clamp(u, kLimitU, 2.0f * kShift - kLimitU);
    const auto i  = static_cast<uint32_t>(static_cast<int32_t>(u * static_cast<float>(kNodeStep)));
    node          = kNode[i][0] + kNode[i][1] * u;
}

// Вход фильтра 6581 в блоке постоянный. Шаг не сменил состояние каскадов -
// их вклад в микшер один на весь блок. Во флеше: зовётся раз на блок.
SOUNDSINTH_NOINLINE bool SidChip::hold(float in, float* direct, uint32_t n, float part) {
    Stage bp = stage_[0], lp = stage_[1];
    const float band = bp.out();
    const Drive& d   = drive(band);
    lp.feed(d, band);
    const float low = square(kGate - lp.out());
    const float x   = (in + low + d.back.at(band)) * part;
    const float hp  = curves_->sum[static_cast<uint32_t>(static_cast<int32_t>(x))].at(x);
    bp.feed(drive(hp), hp);
    if (bp.u != stage_[0].u || bp.node != stage_[0].node || lp.u != stage_[1].u || lp.node != stage_[1].node) return false;
    const float add  = (mode_ & 0x10u) != 0 ? low : 0.0f;
    const float more = ((mode_ & 0x20u) != 0 ? square(kGate - band) : 0.0f) + ((mode_ & 0x40u) != 0 ? square(kGate - hp) : 0.0f);
    for (uint32_t i = 0; i < n; ++i) {
        direct[i] = direct[i] + add + more;
    }
    return true;
}

// Каскады 6581 в вольтах: сумматор, два интегратора, микшер, громкость.
// in и direct - суммы квадратов напряжений от затвора, out - на месте
// direct.
SOUNDSINTH_HOT_SWAP("sid")
void SidChip::analog_6581(const float* in, float* direct, float* to, uint32_t n, uint32_t vol) {
    Curves& c    = *curves_;
    uint32_t ins = 2, directs = 0;
    for (uint32_t v = 0; v < kVoices; ++v) {
        if ((reson_ >> v & 1u) != 0) {
            ++ins;
        } else if (v != 2 || (mode_ & 0x80u) == 0) {
            ++directs;
        }
    }
    if (idle_ < kFilterIdle) {
        idle_    += n;
        Stage bp = stage_[0], lp = stage_[1];
        const float part = kPart[ins] * kQStep;
        if (c.gate != gate_ || c.res != reson_ >> 4 || c.sum_ins != ins) renew(ins);
        const uint32_t mode = mode_ >> 4 & 7u;
        const float use_lp = static_cast<float>(mode & 1u), use_bp = static_cast<float>(mode >> 1 & 1u), use_hp = static_cast<float>(mode >> 2);
        const bool stands = flat_ && hold(in[0], direct, n, part);
        for (uint32_t i = stands ? n : 0; i < n; ++i) {
            const float band = bp.out();
            const Drive& d   = drive(band);
            lp.feed(d, band);
            const float low = square(kGate - lp.out());
            const float x   = (in[i] + low + d.back.at(band)) * part;
            const float hp  = c.sum[static_cast<uint32_t>(static_cast<int32_t>(x))].at(x);
            bp.feed(drive(hp), hp);
            float out = direct[i] + low * use_lp;
            if ((mode & 6u) != 0) out += square(kGate - bp.out()) * use_bp + square(kGate - hp) * use_hp;
            direct[i] = out;
        }
        stage_[0]  = bp;
        stage_[1]  = lp;
        directs   += (mode & 1u) + (mode >> 1 & 1u) + (mode >> 2);
    }
    if (directs == 0) {
        for (uint32_t i = 0; i < n; ++i) {
            direct[i]  = kMixEmpty * place_.gain;
            to[i]     += direct[i];
        }
        return;
    }
    const float part = kPart[directs] * kQStep;
    // Громкость сменилась внутри шага: он один в блоке, выход - между
    // кривыми.
    const uint32_t whole = vol / kStep;
    if (vol % kStep != 0) {
        direct[0]  = between(directs, vol, direct[0] * part) * place_.gain;
        to[0]     += direct[0];
        return;
    }
    if (c.loud_ins != directs || c.loud_vol != whole) {
        c.loud_ins = static_cast<uint8_t>(directs);
        c.loud_vol = static_cast<uint8_t>(whole);
        for (Line& l : c.loud) {
            l.a = 0;
        }
    }
    Line* const loud = c.loud;
    for (uint32_t i = 0; i < n; ++i) {
        const float x = direct[i] * part;
        const auto k  = static_cast<uint32_t>(static_cast<int32_t>(x));
        if (SOUNDSINTH_UNLIKELY(empty(loud[k]))) fill_loud(k);
        const float y  = loud[k].at(x);
        to[i]         += y;
        direct[i]      = y;
    }
}

SOUNDSINTH_HOT_SWAP("sid")
void SidChip::analog_8580(const float* in, float* direct, float* to, uint32_t n, uint32_t vol) {
    const float loud = static_cast<float>(vol) * (1.0f / (15.0f * kStep)) * place_.gain;
    if (idle_ >= kFilterIdle) {
        for (uint32_t i = 0; i < n; ++i) {
            const float y  = direct[i] * loud;
            to[i]         += y;
            direct[i]      = y;
        }
        return;
    }
    idle_           += n;
    const float low = (mode_ & 0x10u) != 0 ? kMix8580 : 0.0f, band = (mode_ & 0x20u) != 0 ? kMix8580 : 0.0f, high = (mode_ & 0x40u) != 0 ? kMix8580 : 0.0f;
    const float w = w0_, damp = damp_;
    float bp = bp_, lp = lp_;
    for (uint32_t i = 0; i < n; ++i) {
        lp             -= w * bp;
        const float hp  = damp * bp - lp - in[i];
        bp             -= w * hp;
        const float y   = (direct[i] + lp * low + bp * band + hp * high) * loud;
        to[i]          += y;
        direct[i]       = y;
    }
    bp_ = bp;
    lp_ = lp;
}

// Аналоговая часть за n шагов, они кончаются на now_; выход - на шину.
// vol - громкость, сумма за такты шага.
SOUNDSINTH_HOT_SWAP("sid")
SOUNDSINTH_NOINLINE SOUNDSINTH_NOCLONE void SidChip::analog(const float* in, float* direct, uint32_t n, uint32_t vol) {
    if ((mode_ & 0x70u) != 0) idle_ = 0;
    const uint32_t at = (now_ - place_.bus->first) / kStep - n;
    float* const to   = place_.bus->y[(place_.sides & 1u) != 0 ? 0 : 1] + at;
    if (old()) {
        analog_6581(in, direct, to, n, vol);
    } else {
        analog_8580(in, direct, to, n, vol);
    }
    if (place_.sides != 3) return;
    float* const other = place_.bus->y[1] + at;
    for (uint32_t i = 0; i < n; ++i) {
        other[i] += direct[i];
    }
}

// Шаг, посчитанный по такту, кончился.
SOUNDSINTH_HOT_SWAP("sid")
void SidChip::finish() {
    float in = 0, direct = 0;
    for (uint32_t v = 0; v < kVoices; ++v) {
        Voice& o      = v_[v];
        const float x = o.quiet ? 0.0f : static_cast<float>((o.sum - zero_ * static_cast<int32_t>(kStep)) * env_[o.env.level()]) * kVoiceUnit;
        o.sum         = 0;
        if ((o.osc.ctrl & 0xf0u) == 0) fade(o);
        if (o.env.silent()) o.quiet = true;
        const float y = old() ? square(kGate - kVoiceRest - kVoiceSpan * x) : x;
        if ((reson_ >> v & 1u) != 0) {
            in += y;
        } else if (v != 2 || (mode_ & 0x80u) == 0) {
            direct += old() ? y : y + kRest8580;
        }
    }
    const uint32_t vol = vol_;
    vol_               = 0;
    flat_              = false;
    analog(&in, &direct, 1, vol);
}

SOUNDSINTH_HOT_SWAP("sid")
void SidChip::run_to(uint32_t cycle) {
    while (static_cast<int32_t>(cycle - now_) > 0) {
        const uint32_t sub  = now_ & (kStep - 1u);
        const uint32_t left = cycle - now_;
        if (sub == 0 && left >= kStep) {
            block(std::min(left / kStep, kBlock));
        } else {
            cycles(std::min(left, kStep - sub));
        }
    }
}

uint32_t SidChip::heard() const {
    uint32_t n = 0;
    for (const Voice& o : v_) {
        n += !o.env.silent() && (o.osc.ctrl & 0xf0u) != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
