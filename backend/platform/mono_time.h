// SPDX-License-Identifier: MIT
#pragma once

// Монотонные микросекунды для логики: таймауты, сроки, отметки в кольцах
// трассировки. На ПК идёт, в отличие от счётчика замеров.
//
// На плате - встроенное чтение таймера: зовётся на каждую команду хоста.
// Вне платы определяет сборка: тесты двигают часы сами.
//
// Счётчик 32-битный и заворачивается раз в 71.6 минуты: сравнивать только
// разности, беззнаковая арифметика заворот переживает.

#include <cstdint>

#if PICO_ON_DEVICE
#include "pico.h" // pico/platform.h напрямую не включается (#error)
#include "hardware/timer.h"
#endif

namespace platform {

#if PICO_ON_DEVICE
inline uint32_t mono_us() {
    return time_us_32();
}
// От 64-битного таймера: заворот раз в 49.7 суток. Деление 32-битных
// микросекунд на 1000 заворачивается на 4294967 мс, и разность через
// заворот неверна.
inline uint32_t mono_ms() {
    return static_cast<uint32_t>(time_us_64() / 1000u);
}
// Пауза занятым ожиданием. Не сон планировщика: на плате её зовёт Core1 с
// шиной, а сон идёт через пул будильников SDK с запретом прерываний.
inline void busy_wait(uint32_t us) {
    busy_wait_us(us);
}
#else
uint32_t mono_us();
uint32_t mono_ms();
void busy_wait(uint32_t us);
#endif

} // namespace platform
