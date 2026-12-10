// SPDX-License-Identifier: MIT
#include "core/chips/vsu.h"

namespace soundsinth::chips {

namespace {

constexpr int32_t kTaps[8] = {14, 10, 13, 4, 8, 6, 9, 11};

} // namespace

void Vsu::init(uint32_t clock) {
    *this      = Vsu{};
    clock_     = static_cast<int32_t>(clock);
    rate_      = clock_ / 120;
    sweep_div_ = 1;
    for (uint32_t ch = 0; ch < 6; ch++) {
        fx_div_[ch]    = 4800;
        intl_div_[ch]  = 4;
        env_div_[ch]   = 4;
        latch_div_[ch] = 120;
    }
}

void Vsu::write(uint32_t a, uint8_t v) {
    a = (a << 2) & 0x7ffu;
    if (a < 0x280) {
        wave_[a >> 7][(a >> 2) & 0x1f] = v & 0x3fu;
        return;
    }
    if (a < 0x400) {
        mod_[(a >> 2) & 0x1f] = v;
        return;
    }
    if (a >= 0x600) return;
    const uint32_t ch = (a >> 6) & 0xfu;
    if (ch > 5) {
        if (a == 0x580 && (v & 1u) != 0) {
            for (uint8_t& c : intl_) {
                c &= static_cast<uint8_t>(~0x80u);
            }
        }
        return;
    }
    switch ((a >> 2) & 0xfu) {
        case 0x0:
            intl_[ch] = v & static_cast<uint8_t>(~0x40u);
            if ((v & 0x80u) != 0) {
                eff_freq_[ch] = freq_[ch];
                freq_cnt_[ch] = (ch == 5 ? 10 : 1) * (2048 - eff_freq_[ch]);
                intl_cnt_[ch] = (v & 0x1f) + 1;
                env_cnt_[ch]  = (env_ctl_[ch] & 7) + 1;
                if (ch == 4) {
                    sweep_cnt_ = (sweep_ctl_ >> 4) & 7;
                    sweep_div_ = (sweep_ctl_ & 0x80u) != 0 ? 8 : 1;
                    mod_pos_   = 0;
                }
                wave_pos_[ch] = 0;
                if (ch == 5) lfsr_ = 1;
                fx_div_[ch]   = 4800;
                intl_div_[ch] = 4;
                env_div_[ch]  = 4;
            }
            break;
        case 0x1:
            left_[ch]  = (v >> 4) & 0xfu;
            right_[ch] = v & 0xfu;
            break;
        case 0x2:
            freq_[ch]     = static_cast<uint16_t>((freq_[ch] & 0xff00u) | v);
            eff_freq_[ch] = (eff_freq_[ch] & 0xff00) | v;
            break;
        case 0x3:
            freq_[ch]     = static_cast<uint16_t>((freq_[ch] & 0x00ffu) | ((v & 7u) << 8));
            eff_freq_[ch] = (eff_freq_[ch] & 0x00ff) | ((v & 7) << 8);
            break;
        case 0x4:
            env_ctl_[ch] = static_cast<uint16_t>((env_ctl_[ch] & 0xff00u) | v);
            env_[ch]     = (v >> 4) & 0xf;
            break;
        case 0x5:
            env_ctl_[ch] = static_cast<uint16_t>((env_ctl_[ch] & 0x00ffu) | (static_cast<uint32_t>(v & (ch >= 4 ? 0x73u : 0x03u)) << 8));
            break;
        case 0x6:
            ram_addr_[ch] = v & 0xfu;
            break;
        case 0x7:
            if (ch == 4) sweep_ctl_ = v;
            break;
        default:
            break;
    }
}

void Vsu::output(uint32_t ch, int32_t& l, int32_t& r) const {
    if ((intl_[ch] & 0x80u) == 0) return;
    int32_t wd = ch == 5 ? static_cast<int32_t>(noise_latch_) : ram_addr_[ch] > 4 ? 0x20 : wave_[ram_addr_[ch]][wave_pos_[ch]];
    int32_t lo = env_[ch] * left_[ch], ro = env_[ch] * right_[ch];
    if (lo != 0) lo = (lo >> 3) + 1;
    if (ro != 0) ro = (ro >> 3) + 1;
    wd -= 0x20;
    l  += wd * lo;
    r  += wd * ro;
}

void Vsu::update(int32_t ts, int32_t& l, int32_t& r) {
    l = r = 0;
    for (uint32_t ch = 0; ch < 6; ch++) {
        int32_t clocks = ts - last_ts_;
        if ((intl_[ch] & 0x80u) == 0) continue;
        while (clocks > 0) {
            int32_t chunk = clocks < fx_div_[ch] ? clocks : fx_div_[ch];
            if (ch == 5) {
                if (chunk > noise_div_) chunk = noise_div_;
            } else if (eff_freq_[ch] >= 2040) {
                if (chunk > latch_div_[ch]) chunk = latch_div_[ch];
            } else if (chunk > freq_cnt_[ch]) {
                chunk = freq_cnt_[ch];
            }
            freq_cnt_[ch] -= chunk;
            while (freq_cnt_[ch] <= 0) {
                if (ch == 5) {
                    const uint32_t fb  = ((lfsr_ >> 7) & 1u) ^ ((lfsr_ >> kTaps[(env_ctl_[5] >> 12) & 7u]) & 1u);
                    lfsr_              = ((lfsr_ << 1) & 0x7fffu) | fb;
                    freq_cnt_[ch]     += 10 * (2048 - eff_freq_[ch]);
                } else {
                    freq_cnt_[ch] += 2048 - eff_freq_[ch];
                    wave_pos_[ch]  = (wave_pos_[ch] + 1) & 0x1f;
                }
            }
            latch_div_[ch] -= chunk;
            while (latch_div_[ch] <= 0) {
                latch_div_[ch] += 120;
            }
            if (ch == 5) {
                noise_div_ -= chunk;
                if (noise_div_ == 0) {
                    noise_div_   = 120;
                    noise_latch_ = ((lfsr_ & 1u) << 6) - (lfsr_ & 1u);
                }
            }
            fx_div_[ch] -= chunk;
            while (fx_div_[ch] <= 0) {
                fx_div_[ch] += 4800;
                intl_div_[ch]--;
                while (intl_div_[ch] <= 0) {
                    intl_div_[ch] += 4;
                    if ((intl_[ch] & 0x20u) != 0 && --intl_cnt_[ch] == 0) intl_[ch] &= static_cast<uint8_t>(~0x80u);
                    env_div_[ch]--;
                    while (env_div_[ch] <= 0) {
                        env_div_[ch] += 4;
                        if ((env_ctl_[ch] & 0x0100u) != 0 && --env_cnt_[ch] == 0) {
                            env_cnt_[ch] = (env_ctl_[ch] & 7) + 1;
                            if ((env_ctl_[ch] & 0x0008u) != 0) {
                                if (env_[ch] < 0xf || (env_ctl_[ch] & 0x200u) != 0) env_[ch] = (env_[ch] + 1) & 0xf;
                            } else if (env_[ch] > 0 || (env_ctl_[ch] & 0x200u) != 0) {
                                env_[ch] = (env_[ch] - 1) & 0xf;
                            }
                        }
                    }
                }
                if (ch != 4) continue;
                // Свип и модуляция частоты пятого канала.
                sweep_div_--;
                while (sweep_div_ <= 0) {
                    sweep_div_ += (sweep_ctl_ & 0x80u) != 0 ? 8 : 1;
                    if (((sweep_ctl_ >> 4) & 7u) == 0 || (env_ctl_[ch] & 0x4000u) == 0) continue;
                    if (sweep_cnt_ != 0) sweep_cnt_--;
                    if (sweep_cnt_ != 0) continue;
                    sweep_cnt_ = (sweep_ctl_ >> 4) & 7;
                    if ((env_ctl_[ch] & 0x1000u) != 0) {
                        if (mod_pos_ < 32 || (env_ctl_[ch] & 0x2000u) != 0) {
                            mod_pos_      &= 0x1f;
                            eff_freq_[ch]  = eff_freq_[ch] + static_cast<int8_t>(mod_[mod_pos_]);
                            eff_freq_[ch]  = eff_freq_[ch] < 0 ? 0 : eff_freq_[ch] > 0x7ff ? 0x7ff : eff_freq_[ch];
                            mod_pos_++;
                        }
                    } else {
                        const int32_t delta = eff_freq_[ch] >> (sweep_ctl_ & 7u);
                        const int32_t f     = eff_freq_[ch] + ((sweep_ctl_ & 8u) != 0 ? delta : -delta);
                        if (f < 0) {
                            eff_freq_[ch] = 0;
                        } else if (f > 0x7ff) {
                            intl_[ch] &= static_cast<uint8_t>(~0x80u);
                        } else {
                            eff_freq_[ch] = f;
                        }
                    }
                }
            }
            clocks -= chunk;
        }
        output(ch, l, r);
    }
    last_ts_ = ts;
}

void Vsu::next(int32_t& l, int32_t& r) {
    tm_smpl_++;
    tm_clk_ = static_cast<int32_t>(static_cast<int64_t>(tm_smpl_) * clock_ / rate_);
    update(tm_clk_, l, r);
    if (last_ts_ >= clock_) {
        last_ts_ -= clock_;
        tm_clk_  -= clock_;
        tm_smpl_ -= rate_;
    }
    l <<= 3;
    r <<= 3;
}

uint32_t Vsu::heard() const {
    uint32_t n = 0;
    for (uint32_t ch = 0; ch < 6; ch++) {
        n += (intl_[ch] & 0x80u) != 0 && env_[ch] != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
