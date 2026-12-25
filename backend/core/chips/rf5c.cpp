// SPDX-License-Identifier: MIT
#include "core/chips/rf5c.h"

#include <cstring>
#include <new>

namespace soundsinth::chips {

namespace {

constexpr uint32_t kRam = 0x10000;
// Адрес канала - позиция в ОЗУ с kAddrFrac разрядами дроби.
constexpr uint32_t kAddrFrac = 11;
// Байт конца сэмпла: дальше - петля.
constexpr uint8_t kLoopMark = 0xff;

constexpr uint32_t ram_index(uint32_t addr) {
    return addr & (kRam - 1u);
}

// ОЗУ чипа от вызывающего - нулями; nullptr - ОЗУ нет.
void clear_ram(uint8_t* ram) {
    if (ram != nullptr) std::memset(ram, 0, kRam);
}

// Заливка с start (уже с банком): не за конец 64 КБ. false - вся за ним.
bool clip_fill(uint32_t start, uint32_t& length) {
    if (start >= kRam) return false;
    if (start + length > kRam) length = kRam - start;
    return true;
}

} // namespace

// --- RF5C68 ---

void Rf5c68::init(uint32_t clock) {
    new (this) Rf5c68();
    rate_ = clock / 384u;
}

void Rf5c68::attach(uint8_t* ram) {
    ram_ = ram;
    clear_ram(ram);
}

void Rf5c68::copy(uint32_t n) {
    for (uint32_t i = 0; i < n && ms_.cur < ms_.end; i++, ms_.cur++) {
        ram_[ms_.cur] = ms_.src(ms_.ctx, ms_.cur - ms_.base);
    }
}

void Rf5c68::flush() {
    if (ms_.cur < ms_.end) copy(ms_.end - ms_.cur);
}

// Канал читает рядом с местом заливки: залитое отступает назад, впереди -
// доливается, как у VGMPlay.
void Rf5c68::sample_check(uint32_t addr, uint16_t speed) {
    const uint32_t spd = speed >= 0x0800 ? speed >> 11 : 1u;
    if (addr >= ms_.cur) {
        if (addr - ms_.cur <= spd * 5u) {
            ms_.cur = ms_.cur >= ms_.base + spd * 4u ? ms_.cur - spd * 4u : ms_.base;
        }
    } else if (ms_.cur - addr <= spd * 5u) {
        if (ms_.cur + spd * 4u >= ms_.end) {
            flush();
        } else {
            copy(spd * 4u);
        }
    }
}

void Rf5c68::next(int32_t& l, int32_t& r) {
    l = r = 0;
    if (ram_ == nullptr) return;
    if (enable_) {
        for (Channel& c : ch_) {
            if (!c.enable) continue;
            const int32_t lv = (c.pan & 0x0f) * c.env, rv = ((c.pan >> 4) & 0x0f) * c.env;
            if (ms_.cur < ms_.end) sample_check(ram_index(c.addr >> kAddrFrac), c.step);
            int32_t s = ram_[ram_index(c.addr >> kAddrFrac)];
            if (s == kLoopMark) {
                c.addr = static_cast<uint32_t>(c.loop) << kAddrFrac;
                s      = ram_[ram_index(c.addr >> kAddrFrac)];
                if (s == kLoopMark) continue;
            }
            c.addr += c.step;
            if ((s & 0x80u) != 0) {
                s &= 0x7f;
                l += (s * lv) >> 5;
                r += (s * rv) >> 5;
            } else {
                l -= (s * lv) >> 5;
                r -= (s * rv) >> 5;
            }
        }
    }
    // Заливка идёт байт за отсчёт.
    if (ms_.cur < ms_.end) copy(1);
}

void Rf5c68::write(uint8_t reg, uint8_t data) {
    Channel& c = ch_[cbank_];
    switch (reg) {
        case 0x00:
            c.env = data;
            break;
        case 0x01:
            c.pan = data;
            break;
        case 0x02:
            c.step = static_cast<uint16_t>((c.step & 0xff00u) | data);
            break;
        case 0x03:
            c.step = static_cast<uint16_t>((c.step & 0x00ffu) | (data << 8));
            break;
        case 0x04:
            c.loop = static_cast<uint16_t>((c.loop & 0xff00u) | data);
            break;
        case 0x05:
            c.loop = static_cast<uint16_t>((c.loop & 0x00ffu) | (data << 8));
            break;
        case 0x06:
            c.start = data;
            if (!c.enable) c.addr = static_cast<uint32_t>(c.start) << (8 + kAddrFrac);
            break;
        case 0x07:
            enable_ = ((data >> 7) & 1u) != 0;
            if ((data & 0x40u) != 0) {
                cbank_ = data & 7u;
            } else {
                wbank_ = data & 15u;
            }
            break;
        case 0x08:
            for (uint32_t i = 0; i < kChannels; i++) {
                ch_[i].enable = ((~data >> i) & 1u) != 0;
                if (!ch_[i].enable) ch_[i].addr = static_cast<uint32_t>(ch_[i].start) << (8 + kAddrFrac);
            }
            break;
        default:
            break;
    }
}

void Rf5c68::mem_write(uint32_t offset, uint8_t data) {
    if (ram_ == nullptr) return;
    flush();
    ram_[(wbank_ * 0x1000u | offset) & 0xffffu] = data;
}

void Rf5c68::write_ram(uint32_t start, uint32_t length, RamSourceFn src, void* ctx) {
    if (ram_ == nullptr) return;
    start |= wbank_ * 0x1000u;
    if (!clip_fill(start, length)) return;
    flush();
    ms_ = Stream{start, start + length, start, src, ctx};
    copy(0x40);
}

uint32_t Rf5c68::heard() const {
    uint32_t n = 0;
    for (const Channel& c : ch_) {
        n += enable_ && c.enable && c.env != 0 ? 1u : 0u;
    }
    return n;
}

// --- RF5C164 ---

void Rf5c164::init(uint32_t clock, bool zero_patch) {
    new (this) Rf5c164();
    zero_patch_ = zero_patch;
    rate_       = clock / 384u;
    step_k_     = 31.8f * 1024.0f / static_cast<float>(rate_);
}

void Rf5c164::attach(uint8_t* ram) {
    ram_ = ram;
    clear_ram(ram);
}

void Rf5c164::next(int32_t& l, int32_t& r) {
    l = r = 0;
    if (ram_ == nullptr || !enable_) return;
    for (Channel& c : ch_) {
        if (!c.enable) continue;
        uint32_t a = c.addr >> kAddrFrac;
        // Метка конца - на петлю; петля на метке - канал молчит.
        if (ram_[ram_index(a)] == kLoopMark) {
            a      = c.loop;
            c.addr = a << kAddrFrac;
            if (ram_[ram_index(a)] == kLoopMark) continue;
        }
        int32_t d = ram_[ram_index(a)];
        if ((d & 0x80u) != 0) {
            d &= 0x7f;
            l -= (d * static_cast<int32_t>(c.mul_l)) >> 5;
            r -= (d * static_cast<int32_t>(c.mul_r)) >> 5;
        } else {
            if (d == 0 && zero_patch_) d = -0x7f;
            l += (d * static_cast<int32_t>(c.mul_l)) >> 5;
            r += (d * static_cast<int32_t>(c.mul_r)) >> 5;
        }
        uint32_t k = a + 1u;
        c.addr     = (c.addr + c.step) & 0x7ffffffu;
        a          = c.addr >> kAddrFrac;
        for (; k < a; k++) {
            if (ram_[ram_index(k)] == kLoopMark) {
                a      = c.loop;
                c.addr = a << kAddrFrac;
                break;
            }
        }
        if (ram_[ram_index(a)] == kLoopMark) c.addr = c.loop << kAddrFrac;
    }
}

void Rf5c164::write(uint8_t reg, uint8_t data) {
    Channel& c = ch_[cur_];
    switch (reg) {
        // ENV*PAN целиком, сдвиг - после умножения на отсчёт (даташит, MAME,
        // GPGX, BlastEm). Gens (VGMPlay, libvgm) сдвигал произведение: тихие
        // каналы молчали.
        case 0x00:
            c.env   = data;
            c.mul_l = data * (c.pan & 0x0fu);
            c.mul_r = data * (c.pan >> 4);
            break;
        case 0x01:
            c.pan   = data;
            c.mul_l = (data & 0x0fu) * c.env;
            c.mul_r = (data >> 4) * c.env;
            break;
        case 0x02:
        case 0x03:
            c.step_b = reg == 0x02 ? (c.step_b & 0xff00u) + data : (c.step_b & 0x00ffu) + (static_cast<uint32_t>(data) << 8);
            c.step   = static_cast<uint32_t>(static_cast<float>(c.step_b) * step_k_);
            break;
        case 0x04:
            c.loop = (c.loop & 0xff00u) + data;
            break;
        case 0x05:
            c.loop = (c.loop & 0x00ffu) + (static_cast<uint32_t>(data) << 8);
            break;
        case 0x06:
            c.start = static_cast<uint32_t>(data) << (kAddrFrac + 8);
            break;
        case 0x07:
            if ((data & 0x40u) != 0) {
                cur_ = data & 7u;
            } else {
                bank_ = (data & 0x0fu) << 12;
            }
            enable_ = (data & 0x80u) != 0;
            break;
        case 0x08: {
            const uint8_t on = static_cast<uint8_t>(data ^ 0xffu);
            for (Channel& x : ch_) {
                if (!x.enable) x.addr = x.start;
            }
            for (uint32_t i = 0; i < kChannels; i++) {
                ch_[i].enable = (on & (1u << i)) != 0;
            }
            break;
        }
        default:
            break;
    }
}

void Rf5c164::mem_write(uint32_t offset, uint8_t data) {
    if (ram_ != nullptr) ram_[(bank_ | offset) & 0xffffu] = data;
}

void Rf5c164::write_ram(uint32_t start, uint32_t length, RamSourceFn src, void* ctx) {
    if (ram_ == nullptr) return;
    start |= bank_;
    if (!clip_fill(start, length)) return;
    for (uint32_t i = 0; i < length; i++) {
        ram_[start + i] = src(ctx, i);
    }
}

uint32_t Rf5c164::heard() const {
    uint32_t n = 0;
    for (const Channel& c : ch_) {
        n += enable_ && c.enable && c.env != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
