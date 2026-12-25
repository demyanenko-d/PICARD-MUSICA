// SPDX-License-Identifier: MIT
#include "core/chips/pokey.h"

#include <cstring>
#include <new>

#include "core/chips/bit_table.h"

namespace soundsinth::chips {

namespace {

constexpr uint32_t kGain = 32767 / 11 / 4;
constexpr int32_t kIdle  = 0x7fffffff;

// Младшие разряды регистра сдвига x = ((x << left) + (x >> right) + add) по
// маске len от нуля, битами: len шагов.
constexpr void poly_fill(uint8_t* bits, uint32_t len, uint32_t left, uint32_t right, uint32_t add) {
    uint32_t x = 0;
    for (uint32_t i = 0; i < len; i++) {
        if ((x & 1u) != 0) bit_set(bits, i);
        x = ((x << left) + (x >> right) + add) & len;
    }
}

template <uint32_t kSize>
struct Poly {
    static constexpr uint32_t kLen = (1u << kSize) - 1u;
    uint8_t bits[(kLen + 7) / 8]   = {};
    constexpr Poly(uint32_t left, uint32_t right, uint32_t add) { poly_fill(bits, kLen, left, right, add); }
    constexpr uint8_t at(uint32_t i) const { return bit_at(bits, i); }
};
constexpr Poly<4> kP4{3, 1, 0x00004};
constexpr Poly<5> kP5{3, 2, 0x00008};
constexpr Poly<9> kP9{8, 1, 0x00180};
constexpr uint32_t kP17Len = (1u << 17) - 1u;

} // namespace

void Pokey::fill_p17(uint8_t* bits) {
    std::memset(bits, 0, kPokeyP17Bytes);
    poly_fill(bits, kP17Len, 16, 1, 0x1c000u);
}

void Pokey::init(const uint8_t* p17) {
    new (this) Pokey();
    p17_bits_ = p17;
}

void Pokey::fire(uint32_t ch) {
    counter_[ch] = audible_[ch] ? divisor_[ch] : kIdle;
    p4_          = (p4_ + polyadjust_) % kP4.kLen;
    p5_          = (p5_ + polyadjust_) % kP5.kLen;
    p9_          = (p9_ + polyadjust_) % kP9.kLen;
    p17_         = (p17_ + polyadjust_) % kP17Len;
    polyadjust_  = 0;
    bool toggle  = false;
    if ((audc_[ch] & kAudcNotPoly5) != 0 || kP5.at(p5_) != 0) {
        // Чистый тон - переключение; шум - выход принимает бит полинома.
        if ((audc_[ch] & kAudcPure) != 0) {
            toggle = true;
        } else if ((audc_[ch] & kAudcPoly4) != 0) {
            toggle = output_[ch] != kP4.at(p4_);
        } else if ((audctl_ & kAudctlPoly9) != 0) {
            toggle = output_[ch] != kP9.at(p9_);
        } else {
            toggle = output_[ch] != bit_at(p17_bits_, p17_);
        }
    }
    if (toggle) {
        if (audible_[ch]) sum_ = output_[ch] != 0 ? sum_ - volume_[ch] : sum_ + volume_[ch];
        output_[ch] ^= 1u;
    }
    // Фильтр: канал 3 гасит выход канала 1, канал 4 - канала 2.
    if (ch >= 2 && (audctl_ & (ch == 2 ? kAudctlCh1Filter : kAudctlCh2Filter)) != 0 && output_[ch - 2] != 0) {
        output_[ch - 2] = 0;
        if (audible_[ch]) sum_ -= volume_[ch - 2];
    }
}

uint32_t Pokey::start() {
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        if (counter_[ch] == 0) fire(ch);
    }
    uint32_t m = kPokeyMaxTicks;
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
            if (ch == 0 && (audctl_ & kAudctlCh12Joined) != 0) mask |= 2u;
            if (ch == 2 && (audctl_ & kAudctlCh34Joined) != 0) mask |= 8u;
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
            clockmult_ = pokey_base_clocks(audctl_);
            break;
        default:
            return;
    }
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        if ((mask & (1u << ch)) == 0) continue;
        const int32_t value = static_cast<int32_t>(pokey_divisor(ch, audctl_, audf_, clockmult_));
        volume_[ch]         = (audc_[ch] & 0x0fu) * kGain;
        divisor_[ch]        = value;
        if (value < counter_[ch]) counter_[ch] = value;
        const bool sound = (audc_[ch] & 0x0fu) != 0 && (audc_[ch] & kAudcVolumeOnly) == 0;
        // Чистый тон выше 22 кГц у чипа не слышен - средний уровень, иначе
        // окно усреднения отсчёта дало бы свист наложения.
        const bool ultra = (audc_[ch] & kAudcPure) != 0 && value < static_cast<int32_t>(ultra_) && !pokey_filtered(ch, audctl_);
        audible_[ch]     = (sound && !ultra) || pokey_clocks_filter(ch, audctl_);
        if (!audible_[ch]) {
            // Постоянный уровень: половина громкости.
            output_[ch]    = 1;
            counter_[ch]   = kIdle;
            volume_[ch]  >>= 1;
        }
    }
    sum_ = 0;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        if (output_[ch] != 0) sum_ += volume_[ch];
    }
}

uint32_t Pokey::heard() const {
    uint32_t n = 0;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        n += audible_[ch] ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
