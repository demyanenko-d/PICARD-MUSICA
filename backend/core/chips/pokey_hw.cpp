// SPDX-License-Identifier: MIT
#include "core/chips/pokey_hw.h"

namespace soundsinth::chips {

namespace {

constexpr uint8_t kNotPoly5   = 0x80;
constexpr uint8_t kPoly4      = 0x40;
constexpr uint8_t kPure       = 0x20;
constexpr uint8_t kVolumeOnly = 0x10;
constexpr uint8_t kPoly9      = 0x80; // AUDCTL
constexpr uint8_t kCh1HiClk   = 0x40;
constexpr uint8_t kCh3HiClk   = 0x20;
constexpr uint8_t kCh12Joined = 0x10;
constexpr uint8_t kCh34Joined = 0x08;
constexpr uint8_t kCh1Filter  = 0x04;
constexpr uint8_t kCh2Filter  = 0x02;
constexpr uint8_t kClk15kHz   = 0x01;

constexpr uint32_t kMaxTicks = 1u << 14;

// Выход ЦАП по сумме громкостей четырёх каналов 0..60: сжатие к большим
// суммам. Своя формула по замеру чипов AMI из ASAP:
// 40.2 * s / (1 + (s / 27.25)^2.2)^(1 / 2.2), отклонение 0.5% (до 1%);
// масштаб - громкость 15 одного канала как у Pokey (15 * 32767 / 11 / 4).
constexpr int16_t kDac[61] = {
    0,     829,   1656,  2478,  3294,  4101,  4895,  5675,  6439,  7183,  7906,  8606,  9283,  9935,  10560, 11160, 11733, 12280, 12800, 13295, 13764,
    14209, 14629, 15028, 15404, 15759, 16094, 16410, 16708, 16989, 17254, 17504, 17740, 17962, 18171, 18369, 18555, 18731, 18898, 19055, 19203, 19343,
    19476, 19602, 19721, 19834, 19941, 20042, 20138, 20230, 20316, 20399, 20478, 20552, 20623, 20691, 20756, 20817, 20876, 20932, 20986,
};

// Последовательности полиномов чипа (как у ASAP): разряд i - выход на
// шаге i от выхода из сброса SKCTL. poly4 и poly5 - готовые узоры; poly9 -
// регистр 9 разрядов, справа налево, новый разряд 8 = разряд 0 XOR 5, выход -
// разряд 0 после шага; poly17 - тот же отвод на 17 разрядах, сдвиг по 8:
// выход шага i - разряд 1 + i % 8 после i / 8 + 1 сдвигов.
constexpr uint32_t kP4Len = 15, kP5Len = 31, kP9Len = 511, kP17Len = (1u << 17) - 1u;
constexpr uint32_t kP4Bits = 0x5370;     // 000011101100101
constexpr uint32_t kP5Bits = 0x65bd44e0; // 0000011100100010101111011010011
struct Poly9 {
    uint8_t bits[(kP9Len + 7) / 8] = {};
    constexpr Poly9() {
        uint32_t x = 0x1ff;
        for (uint32_t i = 0; i < kP9Len; i++) {
            x = (((x >> 5 ^ x) & 1u) << 8) + (x >> 1);
            if ((x & 1u) != 0) bits[i >> 3] = static_cast<uint8_t>(bits[i >> 3] | (1u << (i & 7u)));
        }
    }
    constexpr uint8_t at(uint32_t i) const { return static_cast<uint8_t>((bits[i >> 3] >> (i & 7u)) & 1u); }
};
constexpr Poly9 kP9{};

// Место полинома длины len у канала ch: на ch тактов раньше.
uint32_t back(uint32_t pos, uint32_t ch, uint32_t len) {
    return pos >= ch ? pos - ch : pos + len - ch;
}

} // namespace

void PokeyHw::init() {
    *this      = PokeyHw{};
    uint32_t x = 0x1ffff;
    for (uint32_t i = 0; i < sizeof(p17_bits_); i++) {
        x            = (((x >> 5 ^ x) & 0xffu) << 9) + (x >> 8);
        p17_bits_[i] = static_cast<uint8_t>(x >> 1);
    }
    // Каналы тикают с такта 0 (как у ASAP): первый тик - сразу.
    reperiod();
}

// Канал на 1.79 МГц (сам или старший в паре на 1.79 МГц): в сбросе SKCTL
// делитель 64/15 кГц стоит, такой канал - нет.
bool PokeyHw::fast(uint32_t ch) const {
    static constexpr uint8_t kFast[4] = {kCh1HiClk, kCh1HiClk | kCh12Joined, kCh3HiClk, kCh3HiClk | kCh34Joined};
    return (audctl_ & kFast[ch]) == kFast[ch];
}

// Канал считает: слышен тоном или шумом либо его тик - защёлка фильтра; в
// сбросе SKCTL - только на 1.79 МГц.
bool PokeyHw::counts(uint32_t ch) const {
    if (reset_ && !fast(ch)) return false;
    const bool sound = (audc_[ch] & 0x0Fu) != 0 && (audc_[ch] & kVolumeOnly) == 0;
    return sound || (ch == 2 && (audctl_ & kCh1Filter) != 0) || (ch == 3 && (audctl_ & kCh2Filter) != 0);
}

void PokeyHw::tick(uint32_t ch) {
    counter_[ch] += static_cast<int32_t>(period_[ch]);
    if (ch == 2 && (audctl_ & kCh1Filter) != 0) latch_[0] = out_[0];
    if (ch == 3 && (audctl_ & kCh2Filter) != 0) latch_[1] = out_[1];
    const uint8_t c = audc_[ch];
    // Чистый тон без poly5 идёт и в сбросе SKCTL; остальное в сбросе стоит.
    if ((c & (kNotPoly5 | kPure | kVolumeOnly)) == (kNotPoly5 | kPure)) {
        out_[ch] ^= 1u;
        return;
    }
    if (reset_ || (c & kVolumeOnly) != 0) return;
    if ((c & kNotPoly5) == 0 && ((kP5Bits >> back(p5_, ch, kP5Len)) & 1u) == 0) return;
    if ((c & kPure) != 0) {
        out_[ch] ^= 1u;
    } else if ((c & kPoly4) != 0) {
        out_[ch] = static_cast<uint8_t>((kP4Bits >> back(p4_, ch, kP4Len)) & 1u);
    } else if ((audctl_ & kPoly9) != 0) {
        out_[ch] = kP9.at(back(p9_, ch, kP9Len));
    } else {
        const uint32_t i = back(p17_, ch, kP17Len);
        out_[ch]         = static_cast<uint8_t>((p17_bits_[i >> 3] >> (i & 7u)) & 1u);
    }
}

uint32_t PokeyHw::start() {
    bool changed = false;
    for (uint32_t ch = 0; ch < 4; ch++) {
        if (running_[ch] && counter_[ch] <= 0) {
            tick(ch);
            changed = true;
        }
    }
    if (changed) relevel();
    uint32_t m = kMaxTicks;
    for (uint32_t ch = 0; ch < 4; ch++) {
        if (running_[ch] && static_cast<uint32_t>(counter_[ch]) < m) m = static_cast<uint32_t>(counter_[ch]);
    }
    return m != 0 ? m : 1u;
}

void PokeyHw::advance(uint32_t ticks) {
    now_ += ticks;
    p4_   = (p4_ + ticks) % kP4Len;
    p5_   = (p5_ + ticks) % kP5Len;
    p9_   = (p9_ + ticks) % kP9Len;
    p17_  = (p17_ + ticks) % kP17Len;
    for (uint32_t ch = 0; ch < 4; ch++) {
        if (running_[ch]) counter_[ch] -= static_cast<int32_t>(ticks);
    }
}

// Делитель: 64/15 кГц - AUDF + 1, 1.79 МГц - AUDF + 4, пара на 1.79 МГц -
// 16 разрядов + 7. Новый делитель - со следующего перезапуска счётчика.
void PokeyHw::reperiod() {
    const uint32_t mult = (audctl_ & kClk15kHz) != 0 ? 114u : 28u;
    for (uint32_t ch = 0; ch < 4; ch++) {
        const bool odd   = (ch & 1u) != 0;
        const bool hi    = (audctl_ & (ch < 2 ? kCh1HiClk : kCh3HiClk)) != 0;
        const bool pair  = odd && (audctl_ & (ch == 1 ? kCh12Joined : kCh34Joined)) != 0;
        const uint32_t f = pair ? audf_[ch] * 256u + audf_[ch - 1] : audf_[ch];
        if (pair) {
            period_[ch] = hi ? f + 7u : (f + 1u) * mult;
        } else if (!odd && hi) {
            period_[ch] = f + 4u;
        } else {
            period_[ch] = (f + 1u) * mult;
        }
    }
}

void PokeyHw::relevel() {
    uint32_t s = 0;
    for (uint32_t ch = 0; ch < 4; ch++) {
        const uint32_t v = audc_[ch] & 0x0Fu;
        if ((audc_[ch] & kVolumeOnly) != 0) {
            s += v;
            continue;
        }
        uint8_t o = out_[ch];
        if (ch < 2 && (audctl_ & (ch == 0 ? kCh1Filter : kCh2Filter)) != 0) o ^= latch_[ch];
        if (o != 0) s += v;
    }
    level_ = kDac[s];
}

void PokeyHw::write(uint8_t reg, uint8_t data) {
    // Стоящий канал у чипа тикает: следующий тик - по прежнему делителю до
    // этой записи (новый делитель - после тика, как у идущего).
    for (uint32_t ch = 0; ch < 4; ch++) {
        if (running_[ch]) continue;
        const uint32_t p = period_[ch] != 0 ? period_[ch] : 1u;
        int64_t next     = static_cast<int64_t>(rest_[ch]) - static_cast<int64_t>(now_ - stopped_[ch]);
        if (next < 0) next += (static_cast<uint64_t>(-next) + p - 1u) / p * p;
        rest_[ch]    = static_cast<int32_t>(next);
        stopped_[ch] = now_;
    }
    switch (reg & 15u) {
        case 0:
        case 2:
        case 4:
        case 6:
            audf_[(reg & 15u) / 2u] = data;
            break;
        case 1:
        case 3:
        case 5:
        case 7:
            audc_[(reg & 15u) / 2u] = data;
            break;
        case 8:
            audctl_ = data;
            break;
        case 9: // STIMER: счётчики заново
            reperiod();
            for (uint32_t ch = 0; ch < 4; ch++) {
                counter_[ch] = static_cast<int32_t>(period_[ch]);
                rest_[ch]    = counter_[ch];
                stopped_[ch] = now_;
            }
            break;
        case 15: { // SKCTL: сброс - разряды 0-1 в нуле
            const bool r = (data & 3u) == 0;
            if (reset_ && !r) {
                // Выход из сброса: полиномы - с шага 0 на следующем такте, каналы
                // не на 1.79 МГц - тик сразу.
                p4_ = kP4Len - 1u;
                p5_ = kP5Len - 1u;
                // Фаза полиномов - общий счётчик ASAP за такт до конца его периода
                // (15 * 31 * 511 с poly9, 15 * 31 * 131071 с poly17) по модулю длины каждого.
                const bool nine = (audctl_ & kPoly9) != 0;
                p9_             = nine ? kP9Len - 1u : 22u;
                p17_            = nine ? 106543u : kP17Len - 1u;
                for (uint32_t ch = 0; ch < 4; ch++) {
                    if (fast(ch)) continue;
                    rest_[ch]    = 0;
                    stopped_[ch] = now_;
                }
            }
            reset_ = r;
            break;
        }
        default:
            return;
    }
    reperiod();
    for (uint32_t ch = 0; ch < 4; ch++) {
        const bool want = counts(ch);
        if (want && !running_[ch]) {
            // Счёт с места остановки: до тика - rest_, сведённый на эту запись.
            counter_[ch] = rest_[ch];
            running_[ch] = true;
        } else if (!want && running_[ch]) {
            stopped_[ch] = now_;
            rest_[ch]    = counter_[ch];
            running_[ch] = false;
        }
    }
    relevel();
}

uint32_t PokeyHw::heard() const {
    uint32_t n = 0;
    for (uint32_t ch = 0; ch < 4; ch++) {
        n += (audc_[ch] & 0x0Fu) != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
