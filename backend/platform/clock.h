// SPDX-License-Identifier: MIT
#pragma once

// Микросекунды для замеров занятости ядра. На плате - таймер SDK, встроенно:
// зовётся из кода в SRAM. На ПК всегда 0: от загрузки рендера зависит сброс
// голосов, а выход тестов не должен зависеть от времени.

#include <cstdint>

#if PICO_ON_DEVICE
#include "hardware/timer.h"
#endif

namespace platform {

// false - замеров нет. Производные от времени величины, которые можно
// задать и снаружи (загрузка рендера в тестах сброса голосов), при false
// не пересчитываются.
#if PICO_ON_DEVICE
inline constexpr bool kHasClock = true;
#else
inline constexpr bool kHasClock = false;
#endif

inline uint32_t time_us() {
#if PICO_ON_DEVICE
    return time_us_32();
#else
    return 0;
#endif
}

} // namespace platform
