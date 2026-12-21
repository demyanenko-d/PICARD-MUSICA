// SPDX-License-Identifier: MIT
#pragma once

// Часы шины живых устройств у тестов ПК (machine/hal/live_clock.h).

#include <cstdint>

namespace pc {

// Часы теста в полумикросекундах; nullptr - mono_us, как на плате.
extern const uint64_t* g_live_clock;

} // namespace pc
