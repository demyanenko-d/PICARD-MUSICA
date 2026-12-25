// SPDX-License-Identifier: MIT
#include "core/chips/k054539.h"

#include <cmath>
#include <new>

#include "util/saturate.h"

namespace soundsinth::chips {

namespace {

constexpr float kVolCap = 1.80f;
// Шаги DPCM - степени двойки, как у MAME (PR 9778, 2022) и libvgm: с
// квадратами (VGMPlay 0.4) 2832 из 2834 сэмплов корпуса упирались в край
// шкалы и кончались ступенькой - кодировщик Konami писал под степени двойки.
constexpr int16_t kDpcm[16]    = {0 * 256, 1 * 256,   2 * 256,   4 * 256,   8 * 256,  16 * 256, 32 * 256, 64 * 256,
                                  0 * 256, -64 * 256, -32 * 256, -16 * 256, -8 * 256, -4 * 256, -2 * 256, -1 * 256};
constexpr uint8_t kNoReverbBit = 2;
constexpr uint8_t kAtKeyOnBit  = 4;
// Регистры: канал - kChStride байт с нуля, режим канала - по 2 байта с
// kChMode; ключ вкл/выкл (по разряду канала), ключи, данные и выбор ОЗУ
// реверберации, управление (разряд 0 - звук включён).
constexpr uint32_t kChStride   = 0x20;
constexpr uint32_t kChMode     = 0x200;
constexpr uint32_t kRegKeyOn   = 0x214;
constexpr uint32_t kRegKeyOff  = 0x215;
constexpr uint32_t kRegKeys    = 0x22c;
constexpr uint32_t kRegRamData = 0x22d;
constexpr uint32_t kRegRamSel  = 0x22e;
constexpr uint32_t kRegControl = 0x22f;

} // namespace

void K054539::make_tables() {
    // Громкость: -36 дБ на 0x40, четверть шкалы; панорама - корень.
    for (int32_t i = 0; i < 256; i++) {
        vol_[i] = static_cast<float>(std::pow(10.0, (-36.0 * i / 0x40) / 20.0) / 4.0);
    }
    for (int32_t i = 0; i < 15; i++) {
        pan_[i] = static_cast<float>(std::sqrt(static_cast<double>(i)) / std::sqrt(14.0));
    }
}

void K054539::init(uint32_t clock, uint8_t flags, RomRead rom) {
    new (this) K054539();
    make_tables();
    clock_ = k054539_input_clock(clock);
    flags_ = flags;
    rom_   = rom;
}

// Громкости канала по регистрам b1: стороны по панораме и посыл в
// реверберацию (громкость плюс добавка, не больше 255).
K054539::Mix K054539::mix_of(const uint8_t* b1) const {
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
    return {std::fmin(vol_[vol] * pan_[pan], kVolCap), std::fmin(vol_[vol] * pan_[0xe - pan], kVolCap), std::fmin(vol_[bval] / 2.0f, kVolCap)};
}

void K054539::generate(int16_t* l, int16_t* r, uint32_t n) {
    if ((regs_[kRegControl] & 1u) == 0) {
        for (uint32_t i = 0; i < n; i++) {
            l[i] = r[i] = 0;
        }
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        float lval           = (flags_ & kNoReverbBit) == 0 ? reverb_[reverb_pos_] : 0.0f;
        float rval           = lval;
        reverb_[reverb_pos_] = 0;
        for (uint32_t c = 0; c < kChannels; c++) {
            if ((regs_[kRegKeys] & (1u << c)) == 0) continue;
            uint8_t* const b1     = regs_ + kChStride * c;
            uint8_t* const b2     = regs_ + kChMode + 2u * c;
            Channel& ch           = ch_[c];
            int32_t delta         = b1[0] | (b1[1] << 8) | (b1[2] << 16);
            const Mix mix         = mix_of(b1);
            const float lvol      = mix.l;
            const float rvol      = mix.r;
            const float rbvol     = mix.reverb;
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
                case 0x0:   // 8 разрядов
                case 0x4: { // 16 разрядов
                    const bool wide = (b2[0] & 0xcu) == 0x4u;
                    // Отсчёт ПЗУ в шкале 16 разрядов; -32768 - метка конца.
                    auto fetch = [&](uint32_t at) { return wide ? static_cast<int16_t>(rom(at) | (rom(at + 1u) << 8)) : static_cast<int16_t>(rom(at) << 8); };
                    if (wide) pdelta *= 2;
                    pfrac += delta;
                    while ((pfrac & ~0xffff) != 0) {
                        pfrac += fdelta;
                        pos   += static_cast<uint32_t>(pdelta);
                        pval   = val;
                        val    = fetch(pos);
                        if (val == -32768 && (b2[1] & 1u) != 0) {
                            pos = loop;
                            val = fetch(pos);
                        }
                        if (val == -32768) {
                            if (reg_update()) regs_[kRegKeys] &= static_cast<uint8_t>(~(1u << c));
                            val = 0;
                            break;
                        }
                    }
                    break;
                }
                case 0x8: // DPCM 4 разряда, место - в полубайтах
                    pos   <<= 1;
                    pfrac <<= 1;
                    if ((pfrac & 0x10000u) != 0) {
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
                            if (reg_update()) regs_[kRegKeys] &= static_cast<uint8_t>(~(1u << c));
                            val = 0;
                            break;
                        }
                        val = (pos & 1u) != 0 ? val >> 4 : val & 15;
                        val = pval + kDpcm[val];
                        val = util::clamp_s16(val);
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
            // Отвод в кольцо: rdelta уже со сдвигом reverb_pos_, второй сдвиг - как у MAME.
            const uint32_t reverb_tap = (rdelta + reverb_pos_) & 0x1fffu;
            reverb_[reverb_tap]       = static_cast<int16_t>(reverb_[reverb_tap] + static_cast<int16_t>(static_cast<float>(val) * rbvol));
            ch.pos                    = pos;
            ch.pfrac                  = static_cast<uint32_t>(pfrac);
            ch.pval                   = pval;
            ch.val                    = val;
            if (reg_update()) {
                b1[0x0c] = static_cast<uint8_t>(pos);
                b1[0x0d] = static_cast<uint8_t>(pos >> 8);
                b1[0x0e] = static_cast<uint8_t>(pos >> 16);
            }
        }
        reverb_pos_ = (reverb_pos_ + 1u) & 0x1fffu;
        // Половина шкалы: восемь каналов с реверберацией выходят за 16 разрядов.
        const int32_t lo = static_cast<int32_t>(lval) / 2, ro = static_cast<int32_t>(rval) / 2;
        l[i] = static_cast<int16_t>(util::sat_s16(lo));
        r[i] = static_cast<int16_t>(util::sat_s16(ro));
    }
}

void K054539::write(uint32_t reg, uint8_t data) {
    if (reg >= sizeof(regs_)) return;
    const bool latch = (flags_ & kAtKeyOnBit) != 0 && (regs_[kRegControl] & 1u) != 0;
    if (latch && reg < 0x100) {
        const int32_t offs = static_cast<int32_t>(reg & 0x1fu) - 0xc;
        if (offs >= 0 && offs <= 2) {
            latch_[reg >> 5][offs] = data;
            return;
        }
    } else {
        switch (reg) {
            case kRegKeyOn:
                for (uint32_t c = 0; c < kChannels; c++) {
                    if ((data & (1u << c)) == 0) continue;
                    if (latch) {
                        for (uint32_t k = 0; k < 3; k++) {
                            regs_[(c << 5) + 0xc + k] = latch_[c][k];
                        }
                    }
                    if (reg_update()) regs_[kRegKeys] |= static_cast<uint8_t>(1u << c);
                }
                break;
            case kRegKeyOff:
                for (uint32_t c = 0; c < kChannels; c++) {
                    if ((data & (1u << c)) != 0 && reg_update()) regs_[kRegKeys] &= static_cast<uint8_t>(~(1u << c));
                }
                break;
            case kRegRamData:
                // Запись в ОЗУ реверберации; в ПЗУ - некуда.
                if (regs_[kRegRamSel] == 0x80) reinterpret_cast<uint8_t*>(reverb_)[cur_ptr_] = data;
                if (++cur_ptr_ == (regs_[kRegRamSel] == 0x80 ? 0x4000u : 0x20000u)) cur_ptr_ = 0;
                break;
            case kRegRamSel:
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
    for (uint32_t c = 0; c < kChannels; c++) {
        n += (regs_[kRegKeys] & (1u << c)) != 0 && regs_[kChStride * c + 3u] < 0x40 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
