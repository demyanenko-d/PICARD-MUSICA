// SPDX-License-Identifier: MIT
#include "core/chips/k054539.h"

#include <cmath>

namespace soundsinth::chips {

namespace {

constexpr float kVolCap     = 1.80f;
constexpr int16_t kDpcm[16] = {0 * 256,   1 * 256,   4 * 256,   9 * 256,   16 * 256,  25 * 256, 36 * 256, 49 * 256,
                               -64 * 256, -49 * 256, -36 * 256, -25 * 256, -16 * 256, -9 * 256, -4 * 256, -1 * 256};
constexpr uint8_t kNoReverb = 2;
constexpr uint8_t kAtKeyOn  = 4;

} // namespace

void K054539::make_tables() {
    // Громкость: -36 дБ на 0x40, четверть шкалы; панорама - корень.
    for (int i = 0; i < 256; i++) {
        vol_[i] = static_cast<float>(std::pow(10.0, (-36.0 * i / 0x40) / 20.0) / 4.0);
    }
    for (int i = 0; i < 15; i++) {
        pan_[i] = static_cast<float>(std::sqrt(static_cast<double>(i)) / std::sqrt(14.0));
    }
}

void K054539::init(uint32_t clock, uint8_t flags, ReadFn read, void* ctx) {
    *this = K054539{};
    make_tables();
    clock_ = clock < 1000000u ? clock * 384u : clock;
    flags_ = flags;
    read_  = read;
    ctx_   = ctx;
}

void K054539::generate(int16_t* l, int16_t* r, uint32_t n) {
    if ((regs_[0x22f] & 1u) == 0) {
        for (uint32_t i = 0; i < n; i++) {
            l[i] = r[i] = 0;
        }
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        float lval           = (flags_ & kNoReverb) == 0 ? reverb_[reverb_pos_] : 0.0f;
        float rval           = lval;
        reverb_[reverb_pos_] = 0;
        for (uint32_t c = 0; c < 8; c++) {
            if ((regs_[0x22c] & (1u << c)) == 0) continue;
            uint8_t* const b1   = regs_ + 0x20u * c;
            uint8_t* const b2   = regs_ + 0x200u + 2u * c;
            Channel& ch         = ch_[c];
            int32_t delta       = b1[0] | (b1[1] << 8) | (b1[2] << 16);
            const uint32_t vol  = b1[3];
            const uint32_t bval = vol + b1[4] > 255u ? 255u : vol + b1[4];
            int32_t pan         = b1[5];
            if (pan >= 0x81 && pan <= 0x8f) {
                pan -= 0x81;
            } else if (pan >= 0x11 && pan <= 0x1f) {
                pan -= 0x11;
            } else {
                pan = 0x18 - 0x11;
            }
            const float lvol      = std::fmin(vol_[vol] * pan_[pan], kVolCap);
            const float rvol      = std::fmin(vol_[vol] * pan_[0xe - pan], kVolCap);
            const float rbvol     = std::fmin(vol_[bval] / 2.0f, kVolCap);
            const uint32_t rdelta = (((b1[6] | (b1[7] << 8)) >> 3) + reverb_pos_) & 0x3fffu;
            uint32_t pos          = b1[0x0c] | (b1[0x0d] << 8) | (b1[0x0e] << 16);
            int32_t fdelta = -0x10000, pdelta = 1;
            if ((b2[0] & 0x20u) != 0) {
                delta  = -delta;
                fdelta = 0x10000;
                pdelta = -1;
            }
            int32_t pfrac = 0, val = 0, pval = 0;
            if (pos != ch.pos) {
                ch.pos = pos;
            } else {
                pfrac = static_cast<int32_t>(ch.pfrac);
                val   = ch.val;
                pval  = ch.pval;
            }
            const uint32_t loop = b1[8] | (b1[9] << 8) | (b1[10] << 16);
            switch (b2[0] & 0xcu) {
                case 0x0: // 8 разрядов
                    pfrac += delta;
                    while ((pfrac & ~0xffff) != 0) {
                        pfrac += fdelta;
                        pos   += static_cast<uint32_t>(pdelta);
                        pval   = val;
                        val    = static_cast<int16_t>(rom(pos) << 8);
                        if (val == -32768 && (b2[1] & 1u) != 0) {
                            pos = loop;
                            val = static_cast<int16_t>(rom(pos) << 8);
                        }
                        if (val == -32768) {
                            if (reg_update()) regs_[0x22c] &= static_cast<uint8_t>(~(1u << c));
                            val = 0;
                            break;
                        }
                    }
                    break;
                case 0x4: // 16 разрядов
                    pdelta *= 2;
                    pfrac  += delta;
                    while ((pfrac & ~0xffff) != 0) {
                        pfrac += fdelta;
                        pos   += static_cast<uint32_t>(pdelta);
                        pval   = val;
                        val    = static_cast<int16_t>(rom(pos) | (rom(pos + 1u) << 8));
                        if (val == -32768 && (b2[1] & 1u) != 0) {
                            pos = loop;
                            val = static_cast<int16_t>(rom(pos) | (rom(pos + 1u) << 8));
                        }
                        if (val == -32768) {
                            if (reg_update()) regs_[0x22c] &= static_cast<uint8_t>(~(1u << c));
                            val = 0;
                            break;
                        }
                    }
                    break;
                case 0x8: // DPCM 4 разряда, место - в полубайтах
                    pos   <<= 1;
                    pfrac <<= 1;
                    if ((pfrac & 0x10000) != 0) {
                        pfrac &= 0xffff;
                        pos   |= 1u;
                    }
                    pfrac += delta;
                    while ((pfrac & ~0xffff) != 0) {
                        pfrac += fdelta;
                        pos   += static_cast<uint32_t>(pdelta);
                        pval   = val;
                        val    = rom(pos >> 1);
                        if (val == 0x88 && (b2[1] & 1u) != 0) {
                            pos = loop << 1;
                            val = rom(pos >> 1);
                        }
                        if (val == 0x88) {
                            if (reg_update()) regs_[0x22c] &= static_cast<uint8_t>(~(1u << c));
                            val = 0;
                            break;
                        }
                        val = (pos & 1u) != 0 ? val >> 4 : val & 15;
                        val = pval + kDpcm[val];
                        val = val < -32768 ? -32768 : val > 32767 ? 32767 : val;
                    }
                    pfrac >>= 1;
                    if ((pos & 1u) != 0) pfrac |= 0x8000;
                    pos >>= 1;
                    break;
                default:
                    break;
            }
            lval += static_cast<float>(val) * lvol;
            rval += static_cast<float>(val) * rvol;
            reverb_[(rdelta + reverb_pos_) & 0x1fffu] =
                static_cast<int16_t>(reverb_[(rdelta + reverb_pos_) & 0x1fffu] + static_cast<int16_t>(static_cast<float>(val) * rbvol));
            ch.pos   = pos;
            ch.pfrac = static_cast<uint32_t>(pfrac);
            ch.pval  = pval;
            ch.val   = val;
            if (reg_update()) {
                b1[0x0c] = static_cast<uint8_t>(pos);
                b1[0x0d] = static_cast<uint8_t>(pos >> 8);
                b1[0x0e] = static_cast<uint8_t>(pos >> 16);
            }
        }
        reverb_pos_ = (reverb_pos_ + 1u) & 0x1fffu;
        // Половина шкалы: восемь каналов с реверберацией выходят за 16 разрядов.
        const int32_t lo = static_cast<int32_t>(lval) / 2, ro = static_cast<int32_t>(rval) / 2;
        l[i] = static_cast<int16_t>(lo > 32767 ? 32767 : lo < -32768 ? -32768 : lo);
        r[i] = static_cast<int16_t>(ro > 32767 ? 32767 : ro < -32768 ? -32768 : ro);
    }
}

void K054539::write(uint32_t reg, uint8_t data) {
    if (reg >= sizeof(regs_)) return;
    const bool latch = (flags_ & kAtKeyOn) != 0 && (regs_[0x22f] & 1u) != 0;
    if (latch && reg < 0x100) {
        const int32_t offs = static_cast<int32_t>(reg & 0x1fu) - 0xc;
        if (offs >= 0 && offs <= 2) {
            latch_[reg >> 5][offs] = data;
            return;
        }
    } else {
        switch (reg) {
            case 0x214:
                for (uint32_t c = 0; c < 8; c++) {
                    if ((data & (1u << c)) == 0) continue;
                    if (latch) {
                        for (uint32_t k = 0; k < 3; k++) {
                            regs_[(c << 5) + 0xc + k] = latch_[c][k];
                        }
                    }
                    if (reg_update()) regs_[0x22c] |= static_cast<uint8_t>(1u << c);
                }
                break;
            case 0x215:
                for (uint32_t c = 0; c < 8; c++) {
                    if ((data & (1u << c)) != 0 && reg_update()) regs_[0x22c] &= static_cast<uint8_t>(~(1u << c));
                }
                break;
            case 0x22d:
                // Запись в ОЗУ реверберации; в ПЗУ - некуда.
                if (regs_[0x22e] == 0x80) reinterpret_cast<uint8_t*>(reverb_)[cur_ptr_] = data;
                if (++cur_ptr_ == (regs_[0x22e] == 0x80 ? 0x4000u : 0x20000u)) cur_ptr_ = 0;
                break;
            case 0x22e:
                cur_ptr_ = 0;
                break;
            default:
                break;
        }
    }
    regs_[reg] = data;
}

uint32_t K054539::heard() const {
    uint32_t n = 0;
    for (uint32_t c = 0; c < 8; c++) {
        n += (regs_[0x22c] & (1u << c)) != 0 && regs_[0x20u * c + 3u] < 0x40 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
