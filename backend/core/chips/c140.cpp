// SPDX-License-Identifier: MIT
#include "core/chips/c140.h"

namespace soundsinth::chips {

namespace {

// Разряды режима голоса: знак и модуль (ASIC219), сжатие, петля, инверсия.
constexpr int32_t kModeSignMagBit    = 0x01;
constexpr int32_t kModeCompressedBit = 0x08;
constexpr int32_t kModeLoopBit       = 0x10;
constexpr int32_t kModeInvertBit     = 0x40;
constexpr int16_t kPcmTable[8]       = {0, 16, 48, 112, 240, 496, 1008, 2032};

} // namespace

void C140::init(uint32_t clock, uint8_t type, ReadFn read, void* ctx) {
    *this               = C140{};
    const uint32_t base = clock < 1000000u ? clock : clock / 384u;
    rate_               = base;
    pbase_              = static_cast<float>(base) * 2.0f / static_cast<float>(base);
    type_               = type;
    read_               = read;
    ctx_                = ctx;
}

// Байт сэмпла: адрес через банки платы.
int8_t C140::sample(uint32_t voice, int32_t start, int32_t bank, int32_t pos) const {
    static constexpr uint16_t kBanks219[4] = {0x1f7, 0x1f1, 0x1f3, 0x1f5};
    const int32_t adrs                     = (bank << 16) + start;
    int32_t at                             = 0;
    switch (type_) {
        case kSystem2:
            at = ((adrs & 0x200000) >> 2) | (adrs & 0x7ffff);
            break;
        case kSystem21:
            at = ((adrs & 0x300000) >> 1) + (adrs & 0x7ffff);
            break;
        default:
            at = (regs_[kBanks219[voice / 4u]] & 3) * 0x20000 + adrs;
            break;
    }
    return static_cast<int8_t>(read_(ctx_, static_cast<uint32_t>(at + pos)));
}

void C140::next(int32_t& l, int32_t& r) {
    int16_t lm = 0, rm = 0;
    const uint32_t voices = type_ == kAsic219 ? 16u : 24u;
    for (uint32_t i = 0; i < voices; i++) {
        Voice& v          = v_[i];
        const uint8_t* vr = regs_ + i * 16u;
        if (!v.key) continue;
        const int32_t freq = vr[2] * 256 + vr[3];
        if (freq == 0) continue;
        const int32_t step = static_cast<int32_t>(static_cast<float>(freq) * pbase_);
        const int32_t lvol = (vr[1] * 32) / 24, rvol = (vr[0] * 32) / 24;
        const int32_t size  = v.end - v.start;
        v.offset           += step;
        const int32_t cnt   = (v.offset >> 16) & 0x7fff;
        v.offset           &= 0xffff;
        v.pos              += cnt;
        if (v.pos >= size) {
            if ((v.mode & kModeLoopBit) != 0) {
                v.pos = v.loop - v.start;
            } else {
                v.key = false;
                continue;
            }
        }
        if ((v.mode & kModeCompressedBit) != 0 && type_ != kAsic219) {
            // Сжатый: 5 разрядов мантиссы, 3 - порядок, 13 разрядов.
            const int32_t dt = sample(i, v.start, v.bank, v.pos);
            int32_t sdt      = dt >> 3;
            sdt              = sdt < 0 ? (sdt << (dt & 7)) - kPcmTable[dt & 7] : (sdt << (dt & 7)) + kPcmTable[dt & 7];
            v.prev           = v.last;
            v.last           = sdt;
            v.delta          = v.last - v.prev;
            const int32_t o  = ((v.delta * v.offset) >> 16) + v.prev;
            lm               = static_cast<int16_t>(lm + ((o * lvol) >> 10));
            rm               = static_cast<int16_t>(rm + ((o * rvol) >> 10));
        } else {
            if (cnt != 0) {
                v.prev = v.last;
                if (type_ == kAsic219) {
                    v.last = sample(i, v.start, v.bank, v.pos ^ 1);
                    if ((v.mode & kModeSignMagBit) != 0 && (v.last & 0x80) != 0) v.last = -(v.last & 0x7f);
                    if ((v.mode & kModeInvertBit) != 0) v.last = -v.last;
                } else {
                    v.last = sample(i, v.start, v.bank, v.pos);
                }
                v.delta = v.last - v.prev;
            }
            const int32_t o = ((v.delta * v.offset) >> 16) + v.prev;
            lm              = static_cast<int16_t>(lm + ((o * lvol) >> 5));
            rm              = static_cast<int16_t>(rm + ((o * rvol) >> 5));
        }
    }
    l = 8 * lm;
    r = 8 * rm;
}

void C140::write(uint32_t reg, uint8_t data) {
    reg &= 0x1ffu;
    if (reg >= 0x1f8 && type_ == kAsic219) reg -= 8;
    regs_[reg] = data;
    if (reg >= 0x180 || (reg & 0xfu) != 5) return;
    Voice& v          = v_[reg >> 4];
    const uint8_t* vr = regs_ + (reg & 0x1f0u);
    if ((data & 0x80u) == 0) {
        v.key = false;
        return;
    }
    v.key    = true;
    v.offset = v.pos = v.last = v.prev = v.delta = 0;
    v.bank                                       = vr[4];
    v.mode                                       = data;
    const int32_t mul                            = type_ == kAsic219 ? 2 : 1;
    v.loop                                       = (vr[10] * 256 + vr[11]) * mul;
    v.start                                      = (vr[6] * 256 + vr[7]) * mul;
    v.end                                        = (vr[8] * 256 + vr[9]) * mul;
}

uint32_t C140::heard() const {
    uint32_t n = 0;
    for (uint32_t i = 0; i < kChannels; i++) {
        n += v_[i].key && (regs_[i * 16u] | regs_[i * 16u + 1u]) != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
