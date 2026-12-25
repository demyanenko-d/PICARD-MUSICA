// SPDX-License-Identifier: MIT
#include "core/chips/vsu.h"

#include <new>

#include "platform/compiler.h"

namespace soundsinth::chips {

namespace {

constexpr int32_t kTaps[8] = {14, 10, 13, 4, 8, 6, 9, 11};

} // namespace

void Vsu::init(uint32_t clock) {
    new (this) Vsu();
    clock_     = static_cast<int32_t>(clock);
    rate_      = clock_ / kLatchPeriod;
    ts_step_   = clock_ / rate_;
    ts_rem_    = clock_ % rate_;
    sweep_div_ = 1;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        reset_dividers(ch);
        latch_div_[ch] = kLatchPeriod;
    }
}

void Vsu::reset_dividers(uint32_t ch) {
    fx_div_[ch]   = kFxPeriod;
    intl_div_[ch] = kIntervalDiv;
    env_div_[ch]  = kEnvDiv;
}

// Огибающая неповторная и стоит на крае своего направления: заперта.
namespace {
bool env_at_end(int32_t env, uint16_t ctl) {
    return (ctl & 0x200u) == 0 && ((env == 0 && (ctl & 0x0008u) == 0) || (env == 0xf && (ctl & 0x0008u) != 0));
}
} // namespace

void Vsu::write(uint32_t addr, uint8_t data) {
    addr      = (addr << 2) & 0x7ffu;
    mod_lock_ = 0;
    if (addr < 0x280) {
        wave_[addr >> 7][(addr >> 2) & 0x1fu] = data & 0x3fu;
        return;
    }
    if (addr < 0x400) {
        // Таблица модуляции не пишется, пока звучит пятый канал.
        if ((intl_[kSweepChannel] & kIntlOn) == 0) mod_[(addr >> 2) & 0x1fu] = data;
        return;
    }
    if (addr >= 0x600) return;
    const uint32_t ch = (addr >> 6) & 0xfu;
    if (ch >= kChannels) {
        if (addr == 0x580 && (data & 1u) != 0) {
            for (uint8_t& c : intl_) {
                c &= static_cast<uint8_t>(~kIntlOn);
            }
        }
        return;
    }
    switch ((addr >> 2) & 0xfu) {
        case 0x0:
            intl_[ch] = data & static_cast<uint8_t>(~0x40u);
            if ((data & kIntlOn) != 0) {
                // Частоту после свипа запуск не возвращает (libvgm, Red Viper).
                freq_cnt_[ch] = (ch == kNoiseChannel ? 10 : 1) * (2048 - eff_freq_[ch]);
                intl_cnt_[ch] = (data & 0x1fu) + 1;
                env_cnt_[ch]  = (env_ctl_[ch] & 7) + 1;
                if (ch == kSweepChannel) {
                    sweep_cnt_ = (sweep_ctl_ >> 4) & 7;
                    sweep_div_ = (sweep_ctl_ & 0x80u) != 0 ? 8 : 1;
                    mod_pos_   = 0;
                    mod_state_ = 0;
                }
                wave_pos_[ch] = 0;
                if (ch == kNoiseChannel) lfsr_ = 1;
                env_mask_[ch] = env_at_end(env_[ch], env_ctl_[ch]) ? 1u : 0u;
                reset_dividers(ch);
            }
            break;
        case 0x1:
            left_[ch]  = (data >> 4) & 0xfu;
            right_[ch] = data & 0xfu;
            break;
        case 0x2:
            freq_[ch]     = static_cast<uint16_t>((freq_[ch] & 0xff00u) | data);
            eff_freq_[ch] = (eff_freq_[ch] & 0xff00) | data;
            if (ch == kSweepChannel) mod_lock_ = 1;
            break;
        case 0x3:
            freq_[ch]     = static_cast<uint16_t>((freq_[ch] & 0x00ffu) | ((data & 7u) << 8));
            eff_freq_[ch] = (eff_freq_[ch] & 0x00ff) | ((data & 7) << 8);
            if (ch == kSweepChannel) mod_lock_ = 2;
            break;
        case 0x4:
            env_ctl_[ch]    = static_cast<uint16_t>((env_ctl_[ch] & 0xff00u) | data);
            env_[ch]        = (data >> 4) & 0xfu;
            env_reload_[ch] = static_cast<uint8_t>(env_[ch]);
            if (env_mask_[ch] == 1) env_mask_[ch] = 2;
            break;
        case 0x5:
            env_ctl_[ch] = static_cast<uint16_t>((env_ctl_[ch] & 0x00ffu) | (static_cast<uint32_t>(data & (ch >= 4 ? 0x73u : 0x03u)) << 8));
            if (ch == kNoiseChannel) lfsr_ = 1;
            if (env_mask_[ch] == 0 && env_at_end(env_[ch], env_ctl_[ch])) env_mask_[ch] = 1;
            break;
        case 0x6:
            ram_addr_[ch] = data & 0xfu;
            break;
        case 0x7:
            if (ch == kSweepChannel) sweep_ctl_ = data;
            break;
        default:
            break;
    }
}

void Vsu::output(uint32_t ch, int32_t& l, int32_t& r) const {
    if ((intl_[ch] & kIntlOn) == 0) return;
    int32_t wd = ch == kNoiseChannel ? static_cast<int32_t>(noise_latch_) : ram_addr_[ch] > 4 ? 0x20 : wave_[ram_addr_[ch]][wave_pos_[ch]];
    int32_t lo = env_[ch] * left_[ch], ro = env_[ch] * right_[ch];
    if (lo != 0) lo = (lo >> 3) + 1;
    if (ro != 0) ro = (ro >> 3) + 1;
    wd -= 0x20;
    l  += wd * lo;
    r  += wd * ro;
}

// Тон или шум канала ch на chunk тактов: счётчик частоты, позиция волны или
// LFSR, защёлка выхода шума.
SOUNDSINTH_ALWAYS_INLINE void Vsu::clock_wave(uint32_t ch, int32_t chunk) {
    freq_cnt_[ch] -= chunk;
    while (freq_cnt_[ch] <= 0) {
        if (ch == kNoiseChannel) {
            // XNOR, как у железа (Tech Scroll; libvgm, Furnace).
            const uint32_t fb  = ((lfsr_ >> 7) & 1u) ^ ((lfsr_ >> kTaps[(env_ctl_[kNoiseChannel] >> 12) & 7u]) & 1u) ^ 1u;
            lfsr_              = ((lfsr_ << 1) & 0x7fffu) | fb;
            freq_cnt_[ch]     += 10 * (2048 - eff_freq_[ch]);
        } else {
            freq_cnt_[ch] += 2048 - eff_freq_[ch];
            wave_pos_[ch]  = (wave_pos_[ch] + 1) & 0x1fu;
        }
    }
    latch_div_[ch] -= chunk;
    while (latch_div_[ch] <= 0) {
        latch_div_[ch] += kLatchPeriod;
    }
    if (ch == kNoiseChannel) {
        noise_div_ -= chunk;
        if (noise_div_ == 0) {
            noise_div_   = kLatchPeriod;
            noise_latch_ = ((lfsr_ & 1u) << 6) - (lfsr_ & 1u);
        }
    }
}

// Такт интервала и огибающей канала ch (один период kFxPeriod).
SOUNDSINTH_ALWAYS_INLINE void Vsu::clock_envelope(uint32_t ch) {
    intl_div_[ch]--;
    while (intl_div_[ch] <= 0) {
        intl_div_[ch] += kIntervalDiv;
        if ((intl_[ch] & kIntlAutoStop) != 0 && --intl_cnt_[ch] == 0) intl_[ch] &= static_cast<uint8_t>(~kIntlOn);
        env_div_[ch]--;
        while (env_div_[ch] <= 0) {
            env_div_[ch]     += kEnvDiv;
            const bool up     = (env_ctl_[ch] & 0x0008u) != 0;
            int32_t next_env  = env_[ch];
            if (env_[ch] < 0xf && up) {
                ++next_env;
            } else if (env_[ch] > 0 && !up) {
                --next_env;
            } else if ((env_ctl_[ch] & 0x200u) != 0 && env_mask_[ch] != 2) {
                // Повтор - заново с записанного начального значения.
                next_env      = env_reload_[ch];
                env_mask_[ch] = 0;
            } else if (env_mask_[ch] == 0) {
                env_mask_[ch] = 1;
            }
            if ((env_ctl_[ch] & 0x0100u) != 0 && --env_cnt_[ch] == 0) {
                env_cnt_[ch] = (env_ctl_[ch] & 7) + 1;
                if (env_mask_[ch] == 0) env_[ch] = next_env;
            }
        }
    }
}

// Такт свипа и модуляции частоты пятого канала.
SOUNDSINTH_ALWAYS_INLINE void Vsu::clock_sweep_mod() {
    constexpr uint32_t ch = kSweepChannel;
    // Свип считается на каждом такте эффектов: вверх с переполнением глушит
    // канал, даже если свип выключен (libvgm, PR 2446).
    const int32_t delta = eff_freq_[ch] >> (sweep_ctl_ & 7u);
    int32_t swept       = eff_freq_[ch] + ((sweep_ctl_ & 8u) != 0 ? delta : -delta);
    if ((env_ctl_[ch] & 0x1000u) == 0) {
        if (swept < 0) {
            swept = 0;
        } else if (swept > 0x7ff) {
            intl_[ch] &= static_cast<uint8_t>(~kIntlOn);
        }
    }
    sweep_div_--;
    while (sweep_div_ <= 0) {
        sweep_div_ += (sweep_ctl_ & 0x80u) != 0 ? 8 : 1;
        if (((sweep_ctl_ >> 4) & 7u) == 0 || (env_ctl_[ch] & 0x4000u) == 0) continue;
        if (sweep_cnt_ != 0) sweep_cnt_--;
        if (sweep_cnt_ != 0) continue;
        sweep_cnt_ = (sweep_ctl_ >> 4) & 7;
        if ((env_ctl_[ch] & 0x1000u) != 0) {
            // Модуляция: смещение от записанной частоты с заворотом по 11
            // разрядам, без накопления.
            if (mod_state_ == 0 || (env_ctl_[ch] & 0x2000u) != 0) eff_freq_[ch] = (freq_[ch] + static_cast<int8_t>(mod_[mod_pos_])) & 0x7ff;
            if (mod_state_ == 1) mod_state_ = 2;
            if (mod_lock_ == 1) {
                eff_freq_[ch] = (eff_freq_[ch] & 0x700) | (freq_[ch] & 0xff);
            } else if (mod_lock_ == 2) {
                eff_freq_[ch] = (eff_freq_[ch] & 0xff) | (freq_[ch] & 0x700);
            }
        } else if (mod_state_ < 2) {
            eff_freq_[ch] = swept;
        }
        if (++mod_pos_ >= 32) {
            if (mod_state_ == 0) mod_state_ = 1;
            mod_pos_ = 0;
        }
    }
}

void Vsu::update(int32_t ts, int32_t& l, int32_t& r) {
    l = r = 0;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        int32_t clocks = ts - last_ts_;
        if ((intl_[ch] & kIntlOn) == 0) continue;
        while (clocks > 0) {
            int32_t chunk = clocks < fx_div_[ch] ? clocks : fx_div_[ch];
            if (ch == kNoiseChannel) {
                if (chunk > noise_div_) chunk = noise_div_;
            } else if (eff_freq_[ch] >= 2040) {
                if (chunk > latch_div_[ch]) chunk = latch_div_[ch];
            } else if (chunk > freq_cnt_[ch]) {
                chunk = freq_cnt_[ch];
            }
            clock_wave(ch, chunk);
            fx_div_[ch] -= chunk;
            while (fx_div_[ch] <= 0) {
                fx_div_[ch] += kFxPeriod;
                clock_envelope(ch);
                if (ch == kSweepChannel) clock_sweep_mod();
            }
            clocks -= chunk;
        }
        output(ch, l, r);
    }
    last_ts_ = ts;
}

void Vsu::next(int32_t& l, int32_t& r) {
    ts_      += ts_step_;
    ts_frac_ += ts_rem_;
    if (ts_frac_ >= rate_) {
        ts_frac_ -= rate_;
        ++ts_;
    }
    update(ts_, l, r);
    if (last_ts_ >= clock_) {
        last_ts_ -= clock_;
        ts_      -= clock_;
    }
    l <<= 3;
    r <<= 3;
}

uint32_t Vsu::heard() const {
    uint32_t n = 0;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        n += (intl_[ch] & kIntlOn) != 0 && env_[ch] != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
