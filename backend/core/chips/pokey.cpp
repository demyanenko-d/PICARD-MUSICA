// SPDX-License-Identifier: MIT
#include "core/chips/pokey.h"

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

constexpr uint32_t kGain     = 32767 / 11 / 4;
constexpr int32_t kNever     = 0x7fffffff;
constexpr uint32_t kMaxTicks = 1u << 14;

// Младшие разряды регистра сдвига x = ((x << left) + (x >> right) + add) по
// маске (1 << size) - 1 от нуля, битами.
template <uint32_t kSize>
struct Poly {
    static constexpr uint32_t kLen = (1u << kSize) - 1u;
    uint8_t bits[(kLen + 7) / 8]   = {};
    constexpr Poly(uint32_t left, uint32_t right, uint32_t add) {
        uint32_t x = 0;
        for (uint32_t i = 0; i < kLen; i++) {
            if ((x & 1u) != 0) bits[i >> 3] = static_cast<uint8_t>(bits[i >> 3] | (1u << (i & 7u)));
            x = ((x << left) + (x >> right) + add) & kLen;
        }
    }
    constexpr uint8_t at(uint32_t i) const { return static_cast<uint8_t>((bits[i >> 3] >> (i & 7u)) & 1u); }
};
constexpr Poly<4> kP4{3, 1, 0x00004};
constexpr Poly<5> kP5{3, 2, 0x00008};
constexpr Poly<9> kP9{8, 1, 0x00180};
constexpr uint32_t kP17Len = (1u << 17) - 1u;

} // namespace

void Pokey::init() {
    *this      = Pokey{};
    uint32_t x = 0;
    for (uint32_t i = 0; i < kP17Len; i++) {
        if ((x & 1u) != 0) p17_bits_[i >> 3] = static_cast<uint8_t>(p17_bits_[i >> 3] | (1u << (i & 7u)));
        x = ((x << 16) + (x >> 1) + 0x1c000u) & kP17Len;
    }
}

void Pokey::fire(uint32_t ch) {
    counter_[ch] = audible_[ch] ? divisor_[ch] : kNever;
    p4_          = (p4_ + polyadjust_) % kP4.kLen;
    p5_          = (p5_ + polyadjust_) % kP5.kLen;
    p9_          = (p9_ + polyadjust_) % kP9.kLen;
    p17_         = (p17_ + polyadjust_) % kP17Len;
    polyadjust_  = 0;
    bool toggle  = false;
    if ((audc_[ch] & kNotPoly5) != 0 || kP5.at(p5_) != 0) {
        // Чистый тон - переключение; шум - выход принимает бит полинома.
        if ((audc_[ch] & kPure) != 0) {
            toggle = true;
        } else if ((audc_[ch] & kPoly4) != 0) {
            toggle = output_[ch] != kP4.at(p4_);
        } else if ((audctl_ & kPoly9) != 0) {
            toggle = output_[ch] != kP9.at(p9_);
        } else {
            toggle = output_[ch] != ((p17_bits_[p17_ >> 3] >> (p17_ & 7u)) & 1u);
        }
    }
    if (toggle) {
        if (audible_[ch]) sum_ = output_[ch] != 0 ? sum_ - volume_[ch] : sum_ + volume_[ch];
        output_[ch] ^= 1u;
    }
    // Фильтр: канал 3 гасит выход канала 1, канал 4 - канала 2.
    if (ch >= 2 && (audctl_ & (ch == 2 ? kCh1Filter : kCh2Filter)) != 0 && output_[ch - 2] != 0) {
        output_[ch - 2] = 0;
        if (audible_[ch]) sum_ -= volume_[ch - 2];
    }
}

uint32_t Pokey::start() {
    for (uint32_t ch = 0; ch < 4; ch++) {
        if (counter_[ch] == 0) fire(ch);
    }
    uint32_t m = kMaxTicks;
    for (const int32_t c : counter_) {
        if (static_cast<uint32_t>(c) < m) m = static_cast<uint32_t>(c);
    }
    return m;
}

void Pokey::advance(uint32_t ticks) {
    for (int32_t& c : counter_) {
        c -= static_cast<int32_t>(ticks);
    }
    polyadjust_ += ticks;
}

void Pokey::write(uint8_t reg, uint8_t data) {
    uint32_t mask = 0;
    switch (reg & 15u) {
        case 0:
        case 2:
        case 4:
        case 6: {
            const uint32_t ch = (reg & 15u) / 2u;
            if (data == audf_[ch]) return;
            audf_[ch] = data;
            mask      = 1u << ch;
            // Делитель пары меняется и от младшего канала.
            if (ch == 0 && (audctl_ & kCh12Joined) != 0) mask |= 2u;
            if (ch == 2 && (audctl_ & kCh34Joined) != 0) mask |= 8u;
            break;
        }
        case 1:
        case 3:
        case 5:
        case 7: {
            const uint32_t ch = (reg & 15u) / 2u;
            if (data == audc_[ch]) return;
            audc_[ch] = data;
            mask      = 1u << ch;
            break;
        }
        case 8:
            if (data == audctl_) return;
            audctl_    = data;
            mask       = 15;
            clockmult_ = (audctl_ & kClk15kHz) != 0 ? 114u : 28u;
            break;
        default:
            return;
    }
    for (uint32_t ch = 0; ch < 4; ch++) {
        if ((mask & (1u << ch)) == 0) continue;
        // Делитель: 64/15 кГц - AUDF + 1, 1.79 МГц - AUDF + 4, пара на 1.79
        // МГц - 16 разрядов + 7.
        const bool odd   = (ch & 1u) != 0;
        const bool hi    = (audctl_ & (ch < 2 ? kCh1HiClk : kCh3HiClk)) != 0;
        const bool pair  = odd && (audctl_ & (ch == 1 ? kCh12Joined : kCh34Joined)) != 0;
        const uint32_t f = pair ? audf_[ch] * 256u + audf_[ch - 1] : audf_[ch];
        int32_t value    = 0;
        if (pair) {
            value = static_cast<int32_t>(hi ? f + 7u : (f + 1u) * clockmult_);
        } else if (!odd && hi) {
            value = static_cast<int32_t>(f + 4u);
        } else {
            value = static_cast<int32_t>((f + 1u) * clockmult_);
        }
        volume_[ch]  = (audc_[ch] & 0x0fu) * kGain;
        divisor_[ch] = value;
        if (value < counter_[ch]) counter_[ch] = value;
        audible_[ch] = !((audc_[ch] & kVolumeOnly) != 0 || (audc_[ch] & 0x0fu) == 0) || (ch == 2 && (audctl_ & kCh1Filter) != 0) ||
                       (ch == 3 && (audctl_ & kCh2Filter) != 0);
        if (!audible_[ch]) {
            // Постоянный уровень: половина громкости.
            output_[ch]    = 1;
            counter_[ch]   = kNever;
            volume_[ch]  >>= 1;
        }
    }
    sum_ = 0;
    for (uint32_t ch = 0; ch < 4; ch++) {
        if (output_[ch] != 0) sum_ += volume_[ch];
    }
}

uint32_t Pokey::heard() const {
    uint32_t n = 0;
    for (uint32_t ch = 0; ch < 4; ch++) {
        n += audible_[ch] ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
