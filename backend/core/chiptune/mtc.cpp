// SPDX-License-Identifier: MIT
#include "core/chiptune/mtc.h"

#include <cstring>

#include "platform/compiler.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kChunkHeader = 8; // метка и длина

// Блоки одного уровня подряд: f(метка, данные, длина). Блок длиннее остатка
// кончает уровень, блоки выровнены на 2 байта.
template <class F>
void chunks(const uint8_t* d, uint32_t size, F&& f) {
    for (uint32_t at = 0; size - at >= kChunkHeader;) {
        const uint8_t* const p  = d + at;
        const uint32_t n        = static_cast<uint32_t>(p[4]) << 24 | static_cast<uint32_t>(p[5]) << 16 | static_cast<uint32_t>(p[6]) << 8 | p[7];
        at                     += kChunkHeader;
        if (n > size - at) return;
        f(p, d + at, n);
        at += n;
        if ((n & 1u) != 0 && at < size) ++at;
    }
}

bool is(const uint8_t* id, const char* name) {
    return std::memcmp(id, name, 4) == 0;
}

} // namespace

bool Mtc::sniff(const uint8_t* data, uint32_t size) {
    return size >= kChunkHeader && is(data, "MTC1");
}

SOUNDSINTH_COLD bool Mtc::parse(const uint8_t* data, uint32_t size) {
    bool fits = true;
    chunks(data, size, [&](const uint8_t* id, const uint8_t* tune, uint32_t tune_size) {
        if (!is(id, "MTC1") || parts != 0) return;
        chunks(tune, tune_size, [&](const uint8_t* tag, const uint8_t* d, uint32_t n) {
            if (is(tag, "NAME")) name = {d, n};
            if (is(tag, "AUTH")) author = {d, n};
            if (!is(tag, "TRCK")) return;
            Part first;
            chunks(d, n, [&](const uint8_t* what, const uint8_t* module, uint32_t bytes) {
                if (is(what, "DATA") && first.data == nullptr) first = {module, bytes};
            });
            if (first.data == nullptr || parts == kMaxParts) {
                fits = false;
            } else {
                part[parts++] = first;
            }
        });
    });
    return fits && parts != 0;
}

} // namespace soundsinth::chiptune
