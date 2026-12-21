// SPDX-License-Identifier: MIT
// Часы платформы на ПК: монотонное время процесса.
#include <chrono>

#include "platform/mono_time.h"

namespace {

const auto s_start = std::chrono::steady_clock::now();

uint64_t elapsed_us() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - s_start).count());
}

} // namespace

uint32_t platform::mono_us() {
    return static_cast<uint32_t>(elapsed_us());
}

uint32_t platform::mono_ms() {
    return static_cast<uint32_t>(elapsed_us() / 1000u);
}

void platform::busy_wait(uint32_t us) {
    const uint64_t until = elapsed_us() + us;
    while (elapsed_us() < until) {
    }
}
