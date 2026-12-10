// SPDX-License-Identifier: MIT
#include "core/chips/ymz280b.h"

namespace soundsinth::chips {

namespace {

constexpr uint32_t kFracBits = 14;
constexpr uint32_t kFracOne  = 1u << kFracBits;

constexpr int32_t kIndexScale[8] = {0x0e6, 0x0e6, 0x0e6, 0x0e6, 0x133, 0x199, 0x200, 0x266};

inline int32_t adpcm_diff(uint32_t nib) {
    const int32_t v = static_cast<int32_t>(nib & 7u) * 2 + 1;
    return (nib & 8u) != 0 ? -v : v;
}

} // namespace

void Ymz280b::init(uint32_t clock, ReadFn read, void* ctx) {
    *this   = Ymz280b{};
    master_ = static_cast<double>(clock) / 384.0;
    rate_   = master_ * 2.0;
    read_   = read;
    ctx_    = ctx;
}

void Ymz280b::set_step(Voice& v) const {
    const uint32_t f       = v.mode == 1 ? (v.fnum & 0xffu) : (v.fnum & 0x1ffu);
    const double frequency = master_ * static_cast<double>(f + 1u) * (1.0 / 256.0);
    v.out_step             = static_cast<uint32_t>(frequency * static_cast<double>(kFracOne) / rate_);
}

void Ymz280b::set_volumes(Voice& v) {
    const int32_t level = v.level;
    if (v.pan == 8) {
        v.out_l = v.out_r = level;
    } else if (v.pan < 8) {
        // Панорама 0 - как 1, крайняя левая.
        v.out_l = level;
        v.out_r = v.pan == 0 ? 0 : level * (v.pan - 1) / 7;
    } else {
        v.out_l = level * (15 - v.pan) / 7;
        v.out_r = level;
    }
}

void Ymz280b::write(uint8_t reg, uint8_t data) {
    reg_ = reg;
    if (reg < 0x80) {
        Voice& v = v_[(reg >> 2) & 7u];
        auto put = [&](uint32_t& to, uint32_t shift) { to = (to & ~(0xffu << shift)) | (static_cast<uint32_t>(data) << shift); };
        switch (reg & 0xe3) {
            case 0x00:
                v.fnum = static_cast<uint16_t>((v.fnum & 0x100u) | data);
                set_step(v);
                break;
            case 0x01:
                v.fnum    = static_cast<uint16_t>((v.fnum & 0xffu) | ((data & 1u) << 8));
                v.looping = (data & 0x10u) != 0;
                // Режим 0 - как снятие, режим не меняется.
                if ((data & 0x60u) == 0) {
                    data &= 0x7fu;
                } else {
                    v.mode = static_cast<uint8_t>((data & 0x60u) >> 5);
                }
                if (!v.keyon && (data & 0x80u) != 0 && keyon_en_) {
                    v.playing  = true;
                    v.fading   = false;
                    v.position = v.start;
                    v.signal = v.loop_signal = 0;
                    v.step = v.loop_step = 0x7f;
                    v.loop_count         = 0;
                } else if (v.keyon && (data & 0x80u) == 0) {
                    v.playing = false;
                    v.fading  = false;
                }
                v.keyon = (data & 0x80u) != 0;
                set_step(v);
                break;
            case 0x02:
                v.level = data;
                set_volumes(v);
                break;
            case 0x03:
                v.pan = data & 0x0fu;
                set_volumes(v);
                break;
            default: {
                // 0x20-0x63: start, loop_start, loop_end, stop; строки 0x20, 0x40, 0x60 - разряды 17-24, 9-16, 1-8 адреса в полубайтах.
                uint32_t* const field[4] = {&v.start, &v.loop_start, &v.loop_end, &v.stop};
                put(*field[reg & 3u], 25u - 8u * ((reg >> 5) & 3u));
                break;
            }
        }
    } else if (reg == 0xff) {
        const bool en = (data & 0x80u) != 0;
        if (keyon_en_ && !en) {
            for (Voice& v : v_) {
                v.playing = false;
                v.fading  = false;
            }
        } else if (!keyon_en_ && en) {
            for (Voice& v : v_) {
                if (v.keyon && v.looping) v.playing = true;
            }
        }
        keyon_en_ = en;
    }
}

// Следующий отсчёт сэмпла голоса.
int16_t Ymz280b::next(Voice& v) {
    if (v.fading) {
        const int32_t t = v.curr;
        return static_cast<int16_t>(t < 0 ? -((-t * 15) >> 4) : (t * 15) >> 4);
    }
    if (!v.playing || v.mode == 0) return 0;
    auto byte   = [&](uint32_t nib) { return read_(ctx_, (nib / 2u) & 0xffffffu); };
    int32_t out = 0;
    if (v.mode == 1) {
        const uint32_t val  = static_cast<uint32_t>(byte(v.position) >> ((~v.position & 1u) << 2));
        v.signal            = (v.signal * 254) / 256;
        v.signal           += (v.step * adpcm_diff(val & 15u)) / 8;
        v.signal            = v.signal > 32767 ? 32767 : v.signal < -32768 ? -32768 : v.signal;
        v.step              = (v.step * kIndexScale[val & 7u]) >> 8;
        v.step              = v.step > 0x6000 ? 0x6000 : v.step < 0x7f ? 0x7f : v.step;
        out                 = v.signal;
        v.position++;
        if (v.looping && v.position == v.loop_start && v.loop_count == 0) {
            v.loop_signal = v.signal;
            v.loop_step   = v.step;
        }
    } else if (v.mode == 2) {
        out         = static_cast<int8_t>(byte(v.position)) * 256;
        v.position += 2;
    } else {
        out         = static_cast<int16_t>((byte(v.position) << 8) | byte(v.position + 2u));
        v.position += 4;
    }
    if (v.looping && v.position >= v.loop_end && v.keyon) {
        v.position = v.loop_start;
        if (v.mode == 1) {
            v.signal = v.loop_signal;
            v.step   = v.loop_step;
            v.loop_count++;
        }
    }
    if (v.position >= v.stop) {
        // Конец сэмпла: дальше спад от этого отсчёта.
        v.playing = false;
        v.fading  = true;
    }
    return static_cast<int16_t>(out);
}

void Ymz280b::generate(int32_t* l, int32_t* r, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        l[i] = r[i] = 0;
    }
    for (Voice& v : v_) {
        for (uint32_t i = 0; i < n; i++) {
            if (!v.playing && !v.fading && v.curr == 0 && v.last == 0) {
                v.out_pos = kFracOne;
                break;
            }
            while (v.out_pos >= kFracOne) {
                v.out_pos -= kFracOne;
                v.last     = v.curr;
                v.curr     = next(v);
                if (v.fading && v.curr == 0) v.fading = false;
            }
            const int32_t s  = (v.last * static_cast<int32_t>(kFracOne - v.out_pos) + v.curr * static_cast<int32_t>(v.out_pos)) >> kFracBits;
            l[i]            += s * v.out_l;
            r[i]            += s * v.out_r;
            v.out_pos       += v.out_step;
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        l[i] /= 256;
        r[i] /= 256;
    }
}

uint32_t Ymz280b::heard() const {
    uint32_t n = 0;
    for (const Voice& v : v_) {
        n += v.playing && v.level != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
