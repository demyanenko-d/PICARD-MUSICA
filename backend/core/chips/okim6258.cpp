// SPDX-License-Identifier: MIT
#include "core/chips/okim6258.h"

#include "core/chips/oki_adpcm.h"

namespace soundsinth::chips {

namespace {

constexpr int32_t kIndexShift[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
constexpr uint32_t kDividers[4]  = {1024, 768, 512, 512};
constexpr int32_t kMask          = 1 << 11; // выход 12 разрядов

} // namespace

void Okim6258::init(uint32_t clock, uint8_t divider) {
    *this = Okim6258{};
    oki_diff_table(diff_);
    clock_   = clock;
    divider_ = kDividers[divider & 3u];
    for (uint32_t i = 0; i < 4; i++) {
        clock_buf_[i] = static_cast<uint8_t>(clock >> (8 * i));
    }
}

// Шаг ADPCM с утечкой 245/256.
int32_t Okim6258::adpcm(uint32_t nibble) {
    const int32_t d  = diff_[step_ * 16 + static_cast<int32_t>(nibble & 15u)];
    signal_          = ((d << 8) + signal_ * 245) >> 8;
    signal_          = signal_ > kMask - 1 ? kMask - 1 : signal_ < -kMask ? -kMask : signal_;
    step_           += kIndexShift[nibble & 7u];
    step_            = step_ > 48 ? 48 : step_ < 0 ? 0 : step_;
    return signal_ << 4;
}

void Okim6258::next(int32_t& l, int32_t& r) {
    if (!playing_) {
        l = r = 0;
        return;
    }
    if (shift_ == 0) {
        if (empty_ == 0) {
            data_in_ = buf_[buf_pos_ >> 4];
            buf_pos_ = static_cast<uint8_t>((buf_pos_ + 0x10u) & 0x7fu);
            if ((buf_pos_ >> 4) == (buf_pos_ & 0x0fu)) empty_++;
        } else if (empty_ < 0x80) {
            empty_++;
        }
    }
    const uint32_t nibble = (data_in_ >> shift_) & 15u;
    int32_t s             = 0;
    if (empty_ < 2) {
        s     = adpcm(nibble);
        last_ = s;
    } else {
        // Очередь пуста: выход затухает к нулю.
        if (empty_ >= 3) {
            empty_--;
            signal_ = signal_ * 15 / 16;
            last_   = signal_ << 4;
        }
        s = last_;
    }
    shift_ ^= 4u;
    l       = (pan_ & 2u) != 0 ? 0 : s;
    r       = (pan_ & 1u) != 0 ? 0 : s;
}

void Okim6258::write(uint8_t reg, uint8_t data) {
    switch (reg) {
        case 0x00:
            if ((data & 1u) != 0) {
                playing_ = false;
                return;
            }
            if ((data & 2u) != 0) {
                if (!playing_) {
                    playing_ = true;
                    signal_  = -2;
                    step_    = 0;
                    shift_   = 0;
                    buf_[0]  = data;
                    buf_pos_ = 0x01;
                    empty_   = 0;
                }
                step_  = 0;
                shift_ = 0;
            } else {
                playing_ = false;
            }
            break;
        case 0x01:
            if (empty_ >= 2) buf_pos_ = 0;
            buf_[buf_pos_ & 0x0fu] = data;
            buf_pos_               = static_cast<uint8_t>((buf_pos_ + 1u) & 0xf7u);
            // Очередь полна: следующий байт перепишет этот.
            if ((buf_pos_ >> 4) == (buf_pos_ & 0x0fu)) buf_pos_ = static_cast<uint8_t>((buf_pos_ & 0xf0u) | ((buf_pos_ - 1u) & 7u));
            empty_ = 0;
            break;
        case 0x02:
            pan_ = data;
            break;
        case 0x08:
        case 0x09:
        case 0x0a:
        case 0x0b:
            clock_buf_[reg & 3u] = data;
            if (reg == 0x0b) {
                clock_ = static_cast<uint32_t>(clock_buf_[0]) | (static_cast<uint32_t>(clock_buf_[1]) << 8) | (static_cast<uint32_t>(clock_buf_[2]) << 16) |
                         (static_cast<uint32_t>(clock_buf_[3]) << 24);
            }
            break;
        case 0x0c:
            divider_ = kDividers[data & 3u];
            break;
        default:
            break;
    }
}

} // namespace soundsinth::chips
