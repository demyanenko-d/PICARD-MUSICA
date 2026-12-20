// SPDX-License-Identifier: MIT
#include "core/chips/sn_chip.h"

#include "platform/compiler.h"

namespace soundsinth::chips {

namespace {

// Громкость в Q15 (1.0 = 32768): шаг 2 дБ, 15 - тишина, как у MAME.
constexpr uint16_t kVolume[16] = {32768, 26029, 20675, 16423, 13045, 10362, 8231, 6538, 5193, 4125, 3277, 2603, 2068, 1642, 1305, 0};

} // namespace

void SnChip::init(uint32_t clock_hz, const SnVariant& variant, uint32_t rate_hz) {
    v_ = variant;
    // Отводы - два младших единичных разряда маски; один - он же второй.
    tap1_     = v_.taps & (0u - v_.taps);
    tap2_     = (v_.taps & ~tap1_) ? ((v_.taps & ~tap1_) & (0u - (v_.taps & ~tap1_))) : tap1_;
    feedback_ = 1u << (v_.width - 1u);
    out_.set_clock(clock_hz, rate_hz * (v_.divide8 ? 16u : 2u));
    now_ = 0;
    reset();
}

void SnChip::reset() {
    const bool sega = !v_.freq0_max;
    latch_          = sega ? 3 : 0;
    for (uint32_t i = 0; i < 8; i += 2) {
        regs_[i] = 0;
        // Громкость - тишина до первой записи, как выход MAME и VGMPlay.
        regs_[i + 1u] = 0x0f;
    }
    for (uint32_t c = 0; c < kChannels; ++c) {
        bit_[c]    = 0;
        period_[c] = (sega || c == 3) ? 0 : 0x400;
        next_[c]   = now_ + 1u; // счётчик в нуле: перепад на первом такте
    }
    for (uint32_t c = 0; c < kTones; ++c) {
        set_period(c);
    }
    lfsr_        = feedback_;
    bit_[kNoise] = static_cast<uint8_t>(lfsr_ & 1u);
    stereo_      = 0xff;
    update_activity();
}

void SnChip::set_period(uint32_t c) {
    const uint32_t p = period(c);
    tone_mean_[c]    = out_.shorter_than_sample(p);
}

// Тон слышен: громкость не ноль и он не средний. Шум - громкость не ноль.
void SnChip::update_activity() {
    for (uint32_t c = 0; c < kTones; ++c) {
        on_[c] = (regs_[2u * c + 1u] & 0x0fu) != 0x0fu && !tone_mean_[c];
    }
    // Белый шум с шагом короче отсчёта выхода - средним по отсчёту, без событий.
    const bool heard = (regs_[7] & 0x0fu) != 0x0fu;
    noise_mean_      = heard && (regs_[6] & kNoiseWhite) != 0 && out_.shorter_than_sample(period(kNoise));
    on_[kNoise]      = heard && !noise_mean_;
}

// Неслышные каналы догоняются здесь: тон - разом, чётностью перепадов (период
// меняется только записью), шум - по шагам, без выхода.
void SnChip::catch_up() {
    if (!on_[kNoise] && !noise_mean_ && next_[kNoise] <= now_) {
        const uint32_t p  = period(kNoise);
        uint64_t k        = (now_ - next_[kNoise]) / p + 1u;
        next_[kNoise]    += k * p;
        if (tap1_ == 1u && (regs_[6] & kNoiseWhite) == 0) {
            // Периодический шум с отводом в младшем разряде - вращение регистра
            // width разрядов: k шагов - сдвиг по кругу на k % width.
            const uint32_t r = static_cast<uint32_t>(k % v_.width);
            if (r != 0) {
                const uint32_t mask = (feedback_ << 1) - 1u;
                lfsr_               = ((lfsr_ >> r) | (lfsr_ << (v_.width - r))) & mask;
            }
            bit_[kNoise] = static_cast<uint8_t>(lfsr_ & 1u);
        } else {
            for (; k != 0; --k) {
                noise_step();
            }
        }
    }
    for (uint32_t c = 0; c < kTones; ++c) {
        if (on_[c] || next_[c] > now_) continue;
        const uint32_t p  = period(c);
        const uint64_t k  = (now_ - next_[c]) / p + 1u;
        bit_[c]          ^= static_cast<uint8_t>(k & 1u);
        next_[c]         += k * p;
    }
}

// Шаги шума до такта t (шаг в самом t - уже следующего куска) с площадью
// единиц.
void SnChip::flat_to(uint64_t t) {
    for (const uint32_t p = period(kNoise); next_[kNoise] < t; next_[kNoise] += p) {
        area_ += bit_[kNoise] * (next_[kNoise] - from_);
        from_  = next_[kNoise];
        noise_step();
    }
    area_ += bit_[kNoise] * (t - from_);
    from_  = t;
}

// Среднее шума с начала куска до такта t - уровнем отсчёта перед idx.
void SnChip::flat_put(uint64_t t, uint32_t idx) {
    flat_to(t);
    if (t != start_) {
        const int32_t y = static_cast<int32_t>(kVolume[regs_[7] & 0x0fu] * area_ / (t - start_));
        out_.put_flat(idx, 3, v_.negate ? -y : y);
    }
    start_ = t;
    area_  = 0;
}

void SnChip::settle() {
    catch_up();
}

void SnChip::noise_step() {
    const bool b1   = (lfsr_ & tap1_) != 0;
    const bool b2   = (lfsr_ & tap2_) != (v_.ncr ? tap2_ : 0u);
    lfsr_         >>= 1;
    if (b1 != (b2 && (regs_[6] & kNoiseWhite) != 0)) lfsr_ |= feedback_;
    bit_[kNoise] = static_cast<uint8_t>(lfsr_ & 1u);
}

int32_t SnChip::level(uint32_t c) const {
    const int32_t full = kVolume[regs_[2u * c + 1u] & 0x0fu];
    // Половинки: средний тон - 1, иначе 0 или 2.
    const int32_t half = (c < kTones && tone_mean_[c]) ? 1 : bit_[c] * 2;
    const int32_t y    = (full * half) >> 1;
    return v_.negate ? -y : y;
}

// Сначала уровни, позиция ступеньки - только при смене: шаг шума с тем же
// младшим разрядом уровень не меняет.
void SnChip::emit(uint64_t t) {
    const uint32_t n = noise_mean_ ? kTones : kChannels;
    int32_t y[kChannels];
    bool changed = false;
    for (uint32_t c = 0; c < n; ++c) {
        y[c]     = level(c);
        changed |= y[c] != out_.level(c);
    }
    if (!changed) return;
    const auto p = out_.at(t);
    for (uint32_t c = 0; c < n; ++c) {
        out_.put(p, c, y[c]);
    }
}

// Не встраивается: иначе run_to несёт вторую копию цикла.
SOUNDSINTH_NOINLINE void SnChip::step_to(uint64_t t) {
    // Граница отсчёта: среднее шума за отсчёт перед ней. Меняется только с
    // edge_ (flat_put): деление в first() - раз на отсчёт, не на событие.
    const auto edge_at = [this] { return noise_mean_ && edge_ < batch_ ? out_.first(edge_) : kNever; };
    uint64_t edge      = edge_at();
    for (;;) {
        uint64_t e = kNever;
        for (uint32_t c = 0; c < kChannels; ++c) {
            if (on_[c] && next_[c] < e) e = next_[c];
        }
        if (edge <= e) {
            if (edge > t) break;
            flat_put(edge, edge_++);
            edge = edge_at();
            continue;
        }
        if (e > t) break;
        for (uint32_t c = 0; c < kTones; ++c) {
            if (!on_[c] || next_[c] != e) continue;
            bit_[c]  ^= 1u;
            next_[c]  = e + (period(c));
        }
        if (on_[kNoise] && next_[kNoise] == e) {
            noise_step();
            next_[kNoise] = e + (period(kNoise));
        }
        emit(e);
    }
    if (t > now_) now_ = t;
}

void SnChip::begin(uint32_t n, Row* rows) {
    const uint64_t first = out_.begin(n, rows);
    if (now_ < first) now_ = first;
    batch_ = n < kMaxBatch ? n : kMaxBatch;
    edge_  = 0;
}

void SnChip::run_to(uint64_t units) {
    step_to(units < out_.last() ? units : out_.last());
}

void SnChip::write(uint8_t data) {
    catch_up();
    if (noise_mean_) flat_put(now_, out_.at(now_).idx + 1u);
    const bool latch = (data & 0x80u) != 0;
    if (latch) {
        latch_ = static_cast<uint8_t>((data >> 4) & 7u);
        // NCR: смена вида шума сбрасывает LFSR; regs_[6] - ещё прежний.
        if (v_.ncr && latch_ == 6 && (data & kNoiseWhite) != (regs_[6] & kNoiseWhite)) lfsr_ = feedback_;
    }
    const uint32_t r = latch_;
    // Байт с защёлкой и байт данных шума и громкости - младшая тетрада
    // регистра; байт данных тона - старшие 6 разрядов периода.
    if (!latch && (r == 0 || r == 2 || r == 4)) {
        regs_[r] = static_cast<uint16_t>((regs_[r] & 0x0fu) | ((data & 0x3fu) << 4));
    } else {
        regs_[r] = static_cast<uint16_t>((regs_[r] & 0x3f0u) | (data & 0x0fu));
    }
    switch (r) {
        case 0:
        case 2:
        case 4: {
            const uint32_t c = r >> 1;
            period_[c]       = (regs_[r] != 0 || !v_.freq0_max) ? regs_[r] : 0x400u;
            set_period(c);
            if (r == 4 && (regs_[6] & kNoiseRateMask) == kNoiseRateTone2) period_[kNoise] = period_[2] << 1;
            break;
        }
        case 6:
            period_[kNoise] = (regs_[6] & kNoiseRateMask) == kNoiseRateTone2 ? period_[2] << 1 : 1u << (5u + (regs_[6] & kNoiseRateMask));
            if (!v_.ncr) lfsr_ = feedback_;
            break;
        default: // громкость: пересчитывать нечего
            break;
    }
    update_activity();
    if (noise_mean_) {
        // Среднее - с этого такта.
        start_ = from_ = now_;
        area_          = 0;
        edge_          = out_.at(now_).idx + 1u;
    }
    emit(now_);
}

bool SnChip::end(int16_t* const out[kChannels]) {
    step_to(out_.last());
    catch_up();
    return out_.end(out);
}

} // namespace soundsinth::chips
