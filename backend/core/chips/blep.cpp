// SPDX-License-Identifier: MIT
#include "core/chips/blep.h"

#include "platform/hot_path.h"

namespace soundsinth::chips {

const int16_t kBlepTable[kBlepPhases][kBlepTaps] = {
#include "core/chips/blep_table.inc"
};

// В SRAM, как и код AY: конец каждого батча, по разу на канал.
SOUNDSINTH_HOT_PATH_ATTR("blep_end_row")
bool blep_end_row(int32_t* d, bool open, uint32_t n, int32_t& acc, bool& tail_set, int32_t* tail, int16_t* to) {
    int32_t v = acc;
    // Ступеньки в батче, хвост прошлых или уровень не ноль - канал звучал.
    const bool steps   = open || tail_set;
    const bool sounded = steps || v != 0;
    // Без ступенек уровень постоянный.
    if (!steps) {
        const int16_t level = blep_clip(v);
        for (uint32_t i = 0; i < n; ++i) {
            to[i] = level;
        }
        return sounded;
    }
    // Строка не заведена в батче: хвост прошлых ступенек, дальше нули.
    if (!open) {
        std::memcpy(d, tail, kBlepTaps * sizeof(int32_t));
        std::memset(d + kBlepTaps, 0, n * sizeof(int32_t));
    }
    for (uint32_t i = 0; i < n; ++i) {
        v     += d[i];
        to[i]  = blep_clip(v);
    }
    acc       = v;
    bool rest = false;
    for (uint32_t i = 0; i < kBlepTaps; ++i) {
        tail[i]  = d[n + i];
        rest    |= d[n + i] != 0;
    }
    tail_set = rest;
    return sounded;
}

} // namespace soundsinth::chips
