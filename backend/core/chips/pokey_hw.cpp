// SPDX-License-Identifier: MIT
#include "core/chips/pokey_hw.h"

#include <new>

#include "core/chips/bit_table.h"

namespace soundsinth::chips {

namespace {

// Выход ЦАП по сумме громкостей четырёх каналов 0..60: сжатие к большим
// суммам. Своя формула по замеру чипов AMI из ASAP:
// 40.2 * s / (1 + (s / 27.25)^2.2)^(1 / 2.2), отклонение 0.5% (до 1%);
// масштаб - громкость 15 одного канала как у Pokey (15 * 32767 / 11 / 4).
// Динамик GTIA: перепад 8 << 20 у ASAP против полной шкалы POKEY 1023 << 16,
// то есть 128 / 1023 от kDac[60].
constexpr int32_t kSpeakerStep = 20986 * 128 / 1023;
constexpr int16_t kDac[61]     = {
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
// Период общего счётчика полиномов ASAP с poly9 и с poly17.
constexpr uint32_t kAsapPeriod9  = kP4Len * kP5Len * kP9Len;
constexpr uint32_t kAsapPeriod17 = kP4Len * kP5Len * kP17Len;
static_assert((kAsapPeriod9 - 1u) % kP17Len == 106543u && (kAsapPeriod17 - 1u) % kP9Len == 22u, "phases at the end of the ASAP period");
constexpr uint32_t kP4Bits = 0x5370;     // 000011101100101
constexpr uint32_t kP5Bits = 0x65bd44e0; // 0000011100100010101111011010011
struct Poly9 {
    uint8_t bits[(kP9Len + 7) / 8] = {};
    constexpr Poly9() {
        uint32_t x = 0x1ff;
        for (uint32_t i = 0; i < kP9Len; i++) {
            x = (((x >> 5 ^ x) & 1u) << 8) + (x >> 1);
            if ((x & 1u) != 0) bit_set(bits, i);
        }
    }
    constexpr uint8_t at(uint32_t i) const { return bit_at(bits, i); }
};
constexpr Poly9 kP9{};

// Место полинома длины len у канала ch: на ch тактов раньше.
uint32_t back(uint32_t pos, uint32_t ch, uint32_t len) {
    return pos >= ch ? pos - ch : pos + len - ch;
}

} // namespace

void PokeyHw::fill_p17(uint8_t* bits) {
    uint32_t x = 0x1ffff;
    for (uint32_t i = 0; i < kPokeyP17Bytes; i++) {
        x       = (((x >> 5 ^ x) & 0xffu) << 9) + (x >> 8);
        bits[i] = static_cast<uint8_t>(x >> 1);
    }
}

void PokeyHw::init(const uint8_t* p17) {
    new (this) PokeyHw();
    p17_bits_ = p17;
    // Каналы тикают с такта 0 (как у ASAP): первый тик - сразу.
    reperiod();
}

// Канал на 1.79 МГц (сам или старший в паре на 1.79 МГц): в сбросе SKCTL
// делитель 64/15 кГц стоит, такой канал - нет.
bool PokeyHw::fast(uint32_t ch) const {
    static constexpr uint8_t kFast[kChannels] = {kAudctlCh1HiClk, kAudctlCh1HiClk | kAudctlCh12Joined, kAudctlCh3HiClk, kAudctlCh3HiClk | kAudctlCh34Joined};
    return (audctl_ & kFast[ch]) == kFast[ch];
}

// Канал считает: слышен тоном или шумом либо его тик - защёлка фильтра; в
// сбросе SKCTL - только на 1.79 МГц.
bool PokeyHw::counts(uint32_t ch) const {
    if (reset_ && !fast(ch)) return false;
    const bool sound = (audc_[ch] & 0x0fu) != 0 && (audc_[ch] & kAudcVolumeOnly) == 0;
    // Двухтональный режим: тик канала 2 перезапускает канал 1 (и наоборот при
    // разряде 7 в нуле) - ведущий считает и молча.
    const bool two_tone = (skctl_ & 8u) != 0 && (audctl_ & kAudctlCh12Joined) == 0 && (ch == 1 || (ch == 0 && (skctl_ & 0x80u) == 0));
    return sound || two_tone || pokey_clocks_filter(ch, audctl_);
}

void PokeyHw::tick(uint32_t ch) {
    counter_[ch] += static_cast<int32_t>(period_[ch]);
    if (ch == 2 && (audctl_ & kAudctlCh1Filter) != 0) latch_[0] = out_[0];
    if (ch == 3 && (audctl_ & kAudctlCh2Filter) != 0) latch_[1] = out_[1];
    const uint8_t c = audc_[ch];
    // Чистый тон без poly5 идёт и в сбросе SKCTL; остальное в сбросе стоит.
    if ((c & (kAudcNotPoly5 | kAudcPure | kAudcVolumeOnly)) == (kAudcNotPoly5 | kAudcPure)) {
        out_[ch] ^= 1u;
        return;
    }
    if (reset_ || (c & kAudcVolumeOnly) != 0) return;
    if ((c & kAudcNotPoly5) == 0 && ((kP5Bits >> back(p5_, ch, kP5Len)) & 1u) == 0) return;
    if ((c & kAudcPure) != 0) {
        out_[ch] ^= 1u;
    } else if ((c & kAudcPoly4) != 0) {
        out_[ch] = static_cast<uint8_t>((kP4Bits >> back(p4_, ch, kP4Len)) & 1u);
    } else if ((audctl_ & kAudctlPoly9) != 0) {
        out_[ch] = kP9.at(back(p9_, ch, kP9Len));
    } else {
        const uint32_t i = back(p17_, ch, kP17Len);
        out_[ch]         = bit_at(p17_bits_, i);
    }
}

uint32_t PokeyHw::start() {
    // Порядок тиков такта 3, 4, 1, 2, как у ASAP: тик канала 3 защёлкивает
    // фильтром выход канала 1 до его собственного тика (у железа путь фильтра
    // запаздывает на 1.5 такта - защёлка тоже видит старое значение).
    static constexpr uint8_t kOrder[kChannels] = {2, 3, 0, 1};
    bool changed                               = false;
    for (const uint8_t ch : kOrder) {
        if (!running_[ch] || counter_[ch] > 0) continue;
        tick(ch);
        changed = true;
        // Двухтональный режим SKCTL (ASAP GenerateUntilCycle): тик канала 2 без
        // пары 1+2 перезапускает канал 1, тик канала 1 при разряде 7 в нуле -
        // канал 2.
        if (ch == 1 && (skctl_ & 8u) != 0 && (audctl_ & kAudctlCh12Joined) == 0) restart(0);
        if (ch == 0 && (skctl_ & 0x88u) == 8u) restart(1);
    }
    if (changed) relevel();
    uint32_t m = kPokeyMaxTicks;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        if (running_[ch] && static_cast<uint32_t>(counter_[ch]) < m) m = static_cast<uint32_t>(counter_[ch]);
    }
    return m != 0 ? m : 1u;
}

// Счётчик канала - с полного периода; у стоящего - его остаток.
void PokeyHw::restart(uint32_t ch) {
    if (running_[ch]) {
        counter_[ch] = static_cast<int32_t>(period_[ch]);
    } else {
        rest_[ch]    = static_cast<int32_t>(period_[ch]);
        stopped_[ch] = now_;
    }
}

void PokeyHw::advance(uint32_t ticks) {
    now_ += ticks;
    p4_   = (p4_ + ticks) % kP4Len;
    p5_   = (p5_ + ticks) % kP5Len;
    p9_   = (p9_ + ticks) % kP9Len;
    p17_  = (p17_ + ticks) % kP17Len;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        if (running_[ch]) counter_[ch] -= static_cast<int32_t>(ticks);
    }
}

// Делитель: 64/15 кГц - AUDF + 1, 1.79 МГц - AUDF + 4, пара на 1.79 МГц -
// 16 разрядов + 7. Новый делитель - со следующего перезапуска счётчика.
void PokeyHw::reperiod() {
    const uint32_t mult = pokey_base_clocks(audctl_);
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        period_[ch] = pokey_divisor(ch, audctl_, audf_, mult);
    }
}

void PokeyHw::relevel() {
    uint32_t s = 0;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        const uint32_t v = audc_[ch] & 0x0fu;
        if ((audc_[ch] & kAudcVolumeOnly) != 0) {
            s += v;
            continue;
        }
        uint8_t o = out_[ch];
        if (ch < 2 && (audctl_ & (ch == 0 ? kAudctlCh1Filter : kAudctlCh2Filter)) != 0) o ^= latch_[ch];
        if (o != 0) s += v;
    }
    level_ = kDac[s];
}

void PokeyHw::write(uint8_t reg, uint8_t data) {
    // Стоящий канал у чипа тикает: следующий тик - по прежнему делителю до
    // этой записи (новый делитель - после тика, как у идущего).
    for (uint32_t ch = 0; ch < kChannels; ch++) {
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
        case 9: // STIMER: счётчики заново, выходы и защёлки фильтров - 0, как у ASAP
            reperiod();
            for (uint32_t ch = 0; ch < kChannels; ch++) {
                counter_[ch] = static_cast<int32_t>(period_[ch]);
                rest_[ch]    = counter_[ch];
                stopped_[ch] = now_;
                out_[ch]     = 0;
            }
            latch_[0] = latch_[1] = 0;
            break;
        case 10: // RANDOM у чипа только читается; журнал SAP пишет сюда CONSOL GTIA
            speaker_ = (data & 8u) == 0 ? kSpeakerStep : 0;
            break;
        case 15: { // SKCTL: сброс - разряды 0-1 в нуле
            skctl_       = data;
            const bool r = (data & 3u) == 0;
            if (reset_ && !r) {
                // Выход из сброса: полиномы - с шага 0 на следующем такте, каналы
                // не на 1.79 МГц - тик сразу.
                p4_ = kP4Len - 1u;
                p5_ = kP5Len - 1u;
                // Фаза полиномов - общий счётчик ASAP за такт до конца его периода
                // (15 * 31 * 511 с poly9, 15 * 31 * 131071 с poly17) по модулю длины каждого.
                const bool nine = (audctl_ & kAudctlPoly9) != 0;
                p9_             = nine ? kP9Len - 1u : (kAsapPeriod17 - 1u) % kP9Len;
                p17_            = nine ? (kAsapPeriod9 - 1u) % kP17Len : kP17Len - 1u;
                for (uint32_t ch = 0; ch < kChannels; ch++) {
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
    for (uint32_t ch = 0; ch < kChannels; ch++) {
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
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        n += (audc_[ch] & 0x0fu) != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
