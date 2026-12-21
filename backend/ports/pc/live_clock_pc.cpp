// SPDX-License-Identifier: MIT
// Часы шины живых устройств для тестов ПК: свои часы теста или, без них,
// mono_us, как на плате.
#include "pc/live_clock_pc.h"

#include "platform/mono_time.h"

#include "machine/hal/live_clock.h"
#include "machine/live/live_clock.h"

const uint64_t* pc::g_live_clock = nullptr;

uint64_t machine::hal::live_clock_halves() {
    if (pc::g_live_clock != nullptr) return *pc::g_live_clock;
    static uint32_t s_last = 0, s_wraps = 0;
    const uint32_t us = platform::mono_us();
    if (us < s_last) ++s_wraps;
    s_last = us;
    return ((static_cast<uint64_t>(s_wraps) << 32) | us) * machine::live::kLiveHalvesPerUs;
}
