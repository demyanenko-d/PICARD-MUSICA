// SPDX-License-Identifier: MIT
#pragma once

// Тайминг PSRAM и окно всего чипа для теста в конфигураторе. Реализует
// порт.

#include <cstdint>

namespace platform {

// Делитель SCK от sys и сдвиг выборки данных в полутактах sys (RXDELAY).
struct PsramTiming {
    uint8_t clkdiv;
    uint8_t rxdelay;
};

inline bool operator==(PsramTiming a, PsramTiming b) {
    return a.clkdiv == b.clkdiv && a.rxdelay == b.rxdelay;
}

PsramTiming psram_timing();
// Только когда PSRAM никто не читает и не пишет: загрузка до второго ядра
// или конфигуратор, который PSRAM не трогает.
void psram_timing_set(PsramTiming t);

// Окно чипа: через кэш XIP и мимо него, bytes - объём чипа.
struct PsramTestWindow {
    uint8_t* cached;
    uint8_t* direct;
    uint32_t bytes;
};
PsramTestWindow psram_test_window();
// Грязные строки кэша - в чип, все строки сброшены: следующее чтение через
// кэш идёт из PSRAM.
void psram_test_sync();

} // namespace platform
