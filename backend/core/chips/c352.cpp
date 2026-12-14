// SPDX-License-Identifier: MIT
#include "core/chips/c352.h"

namespace soundsinth::chips {

namespace {

enum : uint16_t {
    kBusyBit     = 0x8000,
    kKeyOnBit    = 0x4000,
    kKeyOffBit   = 0x2000,
    kLoopHistBit = 0x0800,
    kPhaseRlBit  = 0x0200,
    kPhaseFlBit  = 0x0100,
    kPhaseFrBit  = 0x0080,
    kLoopDirBit  = 0x0040,
    kLinkBit     = 0x0020,
    kNoiseBit    = 0x0010,
    kMuLawBit    = 0x0008,
    kNoFilterBit = 0x0004,
    kLoopBit     = 0x0002,
    kReverseBit  = 0x0001,
};

// mu-law: шаг 1, 2, 4, 8, 16 по участкам, верхняя половина - отрицательные.
struct MuLaw {
    int16_t v[256] = {};
    constexpr MuLaw() {
        uint32_t j = 0;
        for (uint32_t i = 0; i < 128; i++) {
            v[i]  = static_cast<int16_t>(j << 5);
            j    += i < 16 ? 1u : i < 24 ? 2u : i < 48 ? 4u : i < 100 ? 8u : 16u;
        }
        for (uint32_t i = 128; i < 256; i++) {
            v[i] = static_cast<int16_t>(~static_cast<uint16_t>(v[i - 128]) & 0xffe0u);
        }
    }
};
constexpr MuLaw kMuLaw{};

inline void ramp(uint16_t& cur, uint32_t to) {
    if (cur > to) {
        cur--;
    } else if (cur < to) {
        cur++;
    }
}

} // namespace

void C352::init(bool mute_rear, ReadFn read, void* ctx) {
    *this      = C352{};
    mute_rear_ = mute_rear;
    read_      = read;
    ctx_       = ctx;
}

void C352::write(uint32_t reg, uint16_t data) {
    if (reg < 0x100) {
        Voice& v                 = v_[reg / 8];
        uint16_t* const field[8] = {&v.vol_f, &v.vol_r, &v.freq, &v.flags, &v.bank, &v.start, &v.end, &v.loop};
        *field[reg % 8]          = data;
    } else if (reg == 0x200) {
        control_ = data;
    } else if (reg == 0x202) {
        for (Voice& v : v_) {
            if ((v.flags & kKeyOnBit) != 0) {
                v.pos     = (static_cast<uint32_t>(v.bank) << 16) | v.start;
                v.sample  = 0;
                v.last    = 0;
                v.counter = 0xffff;
                v.flags   = static_cast<uint16_t>((v.flags | kBusyBit) & ~(kKeyOnBit | kLoopHistBit));
                for (uint16_t& c : v.cur) {
                    c = 0;
                }
            } else if ((v.flags & kKeyOffBit) != 0) {
                v.flags   = static_cast<uint16_t>(v.flags & ~(kBusyBit | kKeyOffBit));
                v.counter = 0xffff;
            }
        }
    }
}

void C352::fetch(Voice& v) {
    v.last = v.sample;
    if ((v.flags & kNoiseBit) != 0) {
        random_  = static_cast<uint16_t>((random_ >> 1) ^ ((0u - (random_ & 1u)) & 0xfff6u));
        v.sample = static_cast<int16_t>(random_);
        return;
    }
    const int8_t s     = static_cast<int8_t>(read_(ctx_, v.pos));
    v.sample           = (v.flags & kMuLawBit) != 0 ? kMuLaw.v[static_cast<uint8_t>(s)] : static_cast<int16_t>(s * 256);
    const uint16_t pos = static_cast<uint16_t>(v.pos);
    if ((v.flags & kLoopBit) != 0 && (v.flags & kReverseBit) != 0) {
        // Туда-обратно: разворот на петле и на конце.
        if ((v.flags & kLoopDirBit) != 0 && pos == v.loop) {
            v.flags = static_cast<uint16_t>(v.flags & ~kLoopDirBit);
        } else if ((v.flags & kLoopDirBit) == 0 && pos == v.end) {
            v.flags = static_cast<uint16_t>(v.flags | kLoopDirBit);
        }
        v.pos += (v.flags & kLoopDirBit) != 0 ? 0xffffffffu : 1u;
    } else if (pos == v.end) {
        if ((v.flags & kLinkBit) != 0 && (v.flags & kLoopBit) != 0) {
            v.pos   = (static_cast<uint32_t>(v.start) << 16) | v.loop;
            v.flags = static_cast<uint16_t>(v.flags | kLoopHistBit);
        } else if ((v.flags & kLoopBit) != 0) {
            v.pos   = (v.pos & 0xff0000u) | v.loop;
            v.flags = static_cast<uint16_t>(v.flags | kLoopHistBit);
        } else {
            v.flags  = static_cast<uint16_t>((v.flags | kKeyOffBit) & ~kBusyBit);
            v.sample = 0;
        }
    } else {
        v.pos += (v.flags & kReverseBit) != 0 ? 0xffffffffu : 1u;
    }
}

void C352::generate(int32_t* l, int32_t* r, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        int32_t out[4] = {};
        for (Voice& v : v_) {
            if ((v.flags & kBusyBit) == 0) continue;
            const uint32_t next = v.counter + v.freq;
            if ((next & 0x10000u) != 0) fetch(v);
            if (((next ^ v.counter) & 0x18000u) != 0) {
                ramp(v.cur[0], v.vol_f >> 8);
                ramp(v.cur[1], v.vol_f & 0xffu);
                ramp(v.cur[2], v.vol_r >> 8);
                ramp(v.cur[3], v.vol_r & 0xffu);
            }
            v.counter = next & 0xffffu;
            int32_t s = v.sample;
            // Интерполяция в беззнаковых 32 разрядах и усечение до 16, как у
            // superctr.
            if ((v.flags & kNoFilterBit) == 0) {
                const uint32_t d = v.counter * static_cast<uint32_t>(v.sample - v.last);
                s                = static_cast<int16_t>(static_cast<uint32_t>(v.last) + (d >> 16));
            }
            const int32_t fl  = (v.flags & kPhaseFlBit) != 0 ? -s : s;
            const int32_t rl  = (v.flags & kPhaseRlBit) != 0 ? -s : s;
            const int32_t fr  = (v.flags & kPhaseFrBit) != 0 ? -s : s;
            out[0]           += (fl * v.cur[0]) >> 8;
            out[2]           += (rl * v.cur[2]) >> 8;
            out[1]           += (fr * v.cur[1]) >> 8;
            out[3]           += (fr * v.cur[3]) >> 8;
        }
        l[i] = mute_rear_ ? out[0] : out[0] + out[2];
        r[i] = mute_rear_ ? out[1] : out[1] + out[3];
    }
}

uint32_t C352::heard() const {
    uint32_t n = 0;
    for (const Voice& v : v_) {
        n += (v.flags & kBusyBit) != 0 && (v.vol_f | v.vol_r) != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
