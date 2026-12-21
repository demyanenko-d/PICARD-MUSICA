// SPDX-License-Identifier: MIT
#pragma once

// Часы шины для живых устройств. Реализует порт: на плате - таймер, из
// которого обработчик шины делает штамп записи; у тестов ПК - свои часы.

#include <cstdint>

namespace machine::hal {

// Сейчас, в полумикросекундах (machine::live::kLiveHalvesPerUs), без
// переполнения: рендер заходит чаще, чем раз в час.
uint64_t live_clock_halves();

} // namespace machine::hal
