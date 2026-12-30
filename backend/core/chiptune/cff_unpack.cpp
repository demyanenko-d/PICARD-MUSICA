// SPDX-License-Identifier: MIT
#include "core/chiptune/cff_unpack.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr char kSign[]        = "YsComp\x07"
                                "CUD1997\x1a\x04";
constexpr uint32_t kSignBytes = 16;
constexpr uint32_t kFirstBits = 9, kMostBits = 16;
constexpr uint32_t kFirstEntry   = 0x104;   // коды 4-0x103 - байты
constexpr uint32_t kLongest      = 0xf0;    // такие строки в словарь не идут
constexpr uint32_t kStringsBytes = 0x10000; // предел словаря трекера, строки с длиной

enum : uint32_t { kEnd, kNextBlock, kMoreBits, kRepeat, kBytes };

// Строка словаря - место в распакованном: выведенная строка и байт за ней.
struct Unpacker {
    const uint8_t* in;
    const uint8_t* end;
    uint8_t* out;
    uint32_t* dictionary; // начало | длина << 16
    uint32_t at = 0, entries = 0, strings = 0;
    uint32_t bits = 0, have = 0, width = 0;
    uint32_t last = 0, last_size = 0; // последняя выведенная строка

    uint32_t code(uint32_t n) {
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) {
            if (have == 0) {
                bits = in < end ? *in++ : 0u;
                have = 8;
            }
            v     |= (bits & 1u) << i;
            bits >>= 1;
            --have;
        }
        return v;
    }
    bool copy(uint32_t from, uint32_t n) {
        if (n > kCffPlainMax - at) return false;
        for (uint32_t i = 0; i < n; ++i) {
            out[at + i] = out[from + i];
        }
        at += n;
        return true;
    }
    // Строка кода - в out.
    bool string(uint32_t c) {
        last = at;
        if (c >= kFirstEntry + entries) {
            last_size = 0;
        } else if (c >= kFirstEntry) {
            const uint32_t e = dictionary[c - kFirstEntry];
            last_size        = e >> 16;
            return copy(e & 0xffffu, last_size);
        } else {
            last_size = 1;
            if (at == kCffPlainMax) return false;
            out[at++] = static_cast<uint8_t>(c - kBytes);
        }
        return true;
    }
    bool block() {
        width   = kFirstBits;
        have    = 0;
        entries = strings = 0;
        return string(code(width));
    }
    bool repeat() {
        const uint32_t size           = code(2) + 1u;
        const uint32_t width_of_count = 4u << code(2);
        const uint32_t count          = code(width_of_count);
        if (size > at || count > kCffPlainMax || count * size > kCffPlainMax - at) return false;
        return copy(at - size, count * size) && string(code(width));
    }
    // В словарь - прошлая строка и первый байт новой; код за словарём - эта
    // же строка, copy допишет её последний байт из самой себя.
    bool next(uint32_t c) {
        const uint32_t from = last, size = last_size + 1u;
        const bool room = size < kLongest && strings + size + 1u <= kStringsBytes && entries < kCffDictionary;
        if (room) {
            dictionary[entries++]  = from | size << 16;
            strings               += size + 1u;
        }
        return string(c);
    }
};

} // namespace

uint32_t cff_unpack(const uint8_t* in, uint32_t bytes, uint8_t* out, uint32_t* dictionary) {
    if (bytes < kSignBytes || std::memcmp(in, kSign, kSignBytes) != 0) return 0;
    Unpacker u{in + kSignBytes, in + bytes, out, dictionary};
    if (!u.block()) return 0;
    for (;;) {
        const uint32_t c = u.code(u.width);
        bool good        = true;
        switch (c) {
            case kEnd:
                return u.at;
            case kNextBlock:
                good = u.block();
                break;
            case kMoreBits:
                good = ++u.width <= kMostBits;
                break;
            case kRepeat:
                good = u.repeat();
                break;
            default:
                good = u.next(c);
                break;
        }
        if (!good) return 0;
    }
}

} // namespace soundsinth::chiptune
