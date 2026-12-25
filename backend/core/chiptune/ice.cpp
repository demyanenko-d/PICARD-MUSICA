// SPDX-License-Identifier: MIT
#include "core/chiptune/ice.h"

#include <cstring>

#include "platform/compiler.h"
#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader  = 12; // "ICE!", длина сжатого с заголовком, длина распакованного
constexpr uint32_t kMaxSize = 1u << 22;

// Биты с конца потока, со старшего бита байта. Единица под данными
// отмечает, сколько бит осталось.
struct Bits {
    const uint8_t* begin;
    const uint8_t* p;
    uint8_t cur;
    bool err = false;

    uint8_t byte() {
        if (p == begin) {
            err = true;
            return 0;
        }
        return *--p;
    }
    uint32_t bit() {
        uint32_t out = cur >> 7;
        cur          = static_cast<uint8_t>(cur << 1);
        if (cur != 0) return out;
        const uint32_t v = byte();
        cur              = static_cast<uint8_t>(v << 1 | out);
        return v >> 7;
    }
    uint32_t bits(uint32_t n) {
        uint32_t v = 0;
        for (; n != 0; --n) {
            v = v << 1 | bit();
        }
        return v;
    }
    // Единиц подряд до нуля, не больше max.
    uint32_t ones(uint32_t max) {
        uint32_t n = 0;
        while (n < max && bit() != 0) {
            ++n;
        }
        return n;
    }
};

// Число байт без сжатия: поле из одних единиц - перейти к следующему.
uint32_t literals(Bits& b) {
    struct Step {
        uint8_t bits;
        uint16_t base;
    };
    static constexpr Step kSteps[] = {{1, 1}, {2, 2}, {2, 5}, {3, 8}, {8, 15}, {15, 270}};
    for (const Step& s : kSteps) {
        const uint32_t v = b.bits(s.bits);
        if (v != (1u << s.bits) - 1u || &s == &kSteps[5]) return s.base + v;
    }
    return 0;
}

} // namespace

SOUNDSINTH_COLD uint32_t ice_unpacked(const uint8_t* in, uint32_t size) {
    if (size <= kHeader || std::memcmp(in, "ICE!", 4) != 0) return 0;
    const uint32_t packed = util::be32(in + 4), whole = util::be32(in + 8);
    return packed > kHeader && packed <= size && whole != 0 && whole <= kMaxSize ? whole : 0u;
}

SOUNDSINTH_COLD bool ice_unpack(const uint8_t* in, uint32_t size, uint8_t* out) {
    const uint32_t whole = ice_unpacked(in, size);
    if (whole == 0) return false;
    Bits b{in + kHeader, in + util::be32(in + 4), 0};
    b.cur = b.byte();
    // Копия уже выведенного (оно выше по памяти): длина от 2, за ней место.
    struct Field {
        uint8_t bits;
        uint16_t base;
    };
    static constexpr Field kLength[] = {{0, 2}, {0, 3}, {1, 4}, {2, 6}, {10, 10}};
    static constexpr Field kFar[]    = {{8, 32}, {5, 0}, {12, 288}};
    uint32_t at                      = whole;
    for (;;) {
        if (b.bit() != 0) {
            uint32_t n = literals(b);
            if (n > at) return false;
            for (; n != 0; --n) {
                out[--at] = b.byte();
            }
        }
        if (b.err) return false;
        if (at == 0) return true;
        const Field& len = kLength[b.ones(4)];
        uint32_t n       = len.base + b.bits(len.bits);
        uint32_t back    = 0; // расстояние
        if (n == 2) {
            back = b.bit() != 0 ? b.bits(9) + 65u : b.bits(6) + 1u;
        } else {
            const Field& far = kFar[b.ones(2)];
            const uint32_t v = b.bits(far.bits) + far.base;
            back             = v != 0 ? n + v - 1u : 1u;
        }
        if (b.err || n > at || back > whole - at) return false;
        for (; n != 0; --n) {
            --at;
            out[at] = out[at + back];
        }
    }
}

} // namespace soundsinth::chiptune
