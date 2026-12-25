// SPDX-License-Identifier: MIT
#include "core/chips/k053260.h"

#include <new>

namespace soundsinth::chips {

namespace {

constexpr int8_t kDpcm[16] = {0, 1, 2, 4, 8, 16, 32, 64, -128, -64, -32, -16, -8, -4, -2, -1};

} // namespace

void K053260::init(uint32_t clock, RomRead rom, SizeFn size) {
    new (this) K053260();
    clock_ = clock;
    rom_   = rom;
    size_  = size;
}

// Шаг по сэмплу на отсчёт чипа, 16.16: вход / (0x1000 - rate) против
// частоты чипа.
uint32_t K053260::delta_of(uint32_t rate) const {
    const double target = static_cast<double>(clock_) / (0x1000 - rate);
    // NOLINTNEXTLINE(bugprone-integer-division): целое деление, как у VGMPlay
    const double base = static_cast<double>(clock_ / 32u);
    const uint32_t v  = static_cast<uint32_t>(65536.0 / (base / target));
    return v != 0 ? v : 1u;
}

void K053260::generate(int16_t* l, int16_t* r, uint32_t n) {
    for (uint32_t j = 0; j < n; j++) {
        int32_t acc_pan     = 0; // доля по pan
        int32_t acc_inv_pan = 0; // доля по 8 - pan
        for (Channel& c : ch_) {
            if (!c.play) continue;
            const uint32_t delta = c.ppcm ? c.delta / 2u : c.delta;
            if ((c.pos >> 16) >= c.size) {
                c.ppcm_data = 0;
                if (c.loop) {
                    c.pos = 0;
                } else {
                    c.play = false;
                    continue;
                }
            }
            const uint32_t base = c.start + (c.bank << 16);
            // Обратный ход читает от base назад, как MAME (9b84136e6) и libvgm.
            const auto at = [&c, base](uint32_t off) { return c.reverse ? base - off : base + off; };
            int8_t d      = 0;
            if (c.ppcm) {
                // Новый полубайт - на старте или когда место перешло через
                // половину байта.
                if (c.pos == 0 || ((c.pos ^ (c.pos - delta)) & 0x8000u) != 0) {
                    const uint8_t b = rom_(at(c.pos >> 16));
                    c.ppcm_data     = static_cast<int8_t>(c.ppcm_data + kDpcm[(c.pos & 0x8000u) != 0 ? (b >> 4) & 15 : b & 15]);
                }
                d = c.ppcm_data;
            } else {
                d = static_cast<int8_t>(rom_(at(c.pos >> 16)));
            }
            c.pos += delta;
            if ((mode_ & 2u) != 0) {
                acc_pan     += (d * static_cast<int32_t>(c.volume * c.pan)) >> 2;
                acc_inv_pan += (d * static_cast<int32_t>(c.volume * (8u - c.pan))) >> 2;
            }
        }
        acc_pan     = acc_pan > 0x8000 ? 0x8000 : acc_pan < -0x8000 ? -0x8000 : acc_pan;
        acc_inv_pan = acc_inv_pan > 0x8000 ? 0x8000 : acc_inv_pan < -0x8000 ? -0x8000 : acc_inv_pan;
        l[j]        = static_cast<int16_t>(acc_inv_pan / 2);
        r[j]        = static_cast<int16_t>(acc_pan / 2);
    }
}

void K053260::write(uint8_t reg, uint8_t data) {
    if (reg > 0x2f) return;
    if (reg == 0x28) {
        const uint8_t t = static_cast<uint8_t>(regs_[reg] ^ data);
        for (uint32_t i = 0; i < 4; i++) {
            if ((t & (1u << i)) == 0) continue;
            Channel& c = ch_[i];
            if ((data & (1u << i)) == 0) {
                c.play = false;
                continue;
            }
            c.play      = true;
            c.pos       = 0;
            c.ppcm_data = 0;
            // Границы ПЗУ: начало за концом - молчит, хвост - обрезан.
            const uint32_t rom   = size_ != nullptr ? size_(rom_.ctx) : 0u;
            const int32_t start  = static_cast<int32_t>((c.bank << 16) + c.start);
            const int32_t finish = start + static_cast<int32_t>(c.size) - 1;
            const bool reverse   = ((data >> (i + 4u)) & 1u) != 0;
            if (start > static_cast<int32_t>(rom)) {
                c.play = false;
            } else if (reverse) {
                if (start - static_cast<int32_t>(c.size) + 1 < 0) c.size = static_cast<uint32_t>(start) + 1u;
            } else if (finish > static_cast<int32_t>(rom)) {
                c.size = rom - static_cast<uint32_t>(start);
            }
        }
        // Направление - при каждой записи, у всех голосов (MAME 6dc6efdbb).
        for (uint32_t i = 0; i < 4; i++) {
            ch_[i].reverse = ((data >> (i + 4u)) & 1u) != 0;
        }
        regs_[reg] = data;
        return;
    }
    regs_[reg] = data;
    if (reg < 8) return;
    if (reg < 0x28) {
        Channel& c = ch_[(reg - 8u) / 8u];
        switch ((reg - 8u) & 7u) {
            case 0:
                c.rate  = (c.rate & 0x0f00u) | data;
                c.delta = delta_of(c.rate);
                break;
            case 1:
                c.rate  = (c.rate & 0x00ffu) | ((data & 0x0fu) << 8);
                c.delta = delta_of(c.rate);
                break;
            case 2:
                c.size = (c.size & 0xff00u) | data;
                break;
            case 3:
                c.size = (c.size & 0x00ffu) | (static_cast<uint32_t>(data) << 8);
                break;
            case 4:
                c.start = (c.start & 0xff00u) | data;
                break;
            case 5:
                c.start = (c.start & 0x00ffu) | (static_cast<uint32_t>(data) << 8);
                break;
            case 6:
                c.bank = data;
                break;
            default:
                c.volume = ((data & 0x7fu) << 1) | (data & 1u);
                break;
        }
        return;
    }
    switch (reg) {
        case 0x2a:
            for (uint32_t i = 0; i < 4; i++) {
                ch_[i].loop = (data & (1u << i)) != 0;
                ch_[i].ppcm = (data & (1u << (i + 4u))) != 0;
            }
            break;
        case 0x2c:
            ch_[0].pan = data & 7u;
            ch_[1].pan = (data >> 3) & 7u;
            break;
        case 0x2d:
            ch_[2].pan = data & 7u;
            ch_[3].pan = (data >> 3) & 7u;
            break;
        case 0x2f:
            mode_ = data & 7u;
            break;
        default:
            break;
    }
}

uint32_t K053260::heard() const {
    uint32_t n = 0;
    for (const Channel& c : ch_) {
        n += c.play && c.volume != 0 && (mode_ & 2u) != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
