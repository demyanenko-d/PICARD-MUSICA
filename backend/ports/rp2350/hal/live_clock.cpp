// SPDX-License-Identifier: MIT
#include "machine/hal/live_clock.h"

#include "platform/mono_time.h"
#include "machine/live/live_clock.h"

namespace {

// Не bus_clock_now: тот живёт в банках Beta Disk и вне TR-DOS не существует.
// Перенос 32 разрядов микросекунд считается здесь.
uint32_t s_us_last  = 0;
uint32_t s_us_wraps = 0;

} // namespace

uint64_t machine::hal::live_clock_halves() {
    const uint32_t us = platform::mono_us();
    if (us < s_us_last) ++s_us_wraps;
    s_us_last = us;
    return ((static_cast<uint64_t>(s_us_wraps) << 32) | us) * machine::live::kLiveHalvesPerUs;
}
