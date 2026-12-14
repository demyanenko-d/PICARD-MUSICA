// SPDX-License-Identifier: MIT
#pragma once

// Драйвер PSRAM AP Memory APS6404L-3SQR (8 МБ, QPI, QMI XIP CS1).
//
// Подключение: CS - вывод rp2350::hostlink::kPinPsramCs, функция
// GPIO_FUNC_XIP_CS1; SCK/DQ0-3 - встроенные пины QMI, драйвер их не
// трогает.
//
// Адрес (XIP M1): rp2350::psram::kXipBase, кэшируемый write-back алиас 0x11000000.
// Читает и пишет PSRAM ядро, у драйвера - только старт, сброс кэша и
// самотест.
//
// psram_init() - один раз при старте на Core0, после установки
// системной частоты (тайминги QMI считаются от clock_get_hz(clk_sys)) и
// до multicore_launch_core1: Core1 должен видеть готовую PSRAM.

#include <cstdint>

namespace rp2350::psram {

// clkdiv - делитель SCK от sys, rxdelay - сдвиг выборки в полутактах sys.
void psram_init(uint32_t clkdiv, uint32_t rxdelay);

// Сменить делитель и сдвиг выборки, прочие поля тайминга - как были. Только
// когда PSRAM никто не читает и не пишет.
void psram_set_timing(uint32_t clkdiv, uint32_t rxdelay);
void psram_get_timing(uint32_t& clkdiv, uint32_t& rxdelay);

// Сбрасывает грязные строки кэша XIP в PSRAM. Не зовётся: xip_cache_clean_all
// инвалидирует весь кэш, и код Core0 во флеше тоже - под звуком щелчки.
void psram_flush();

// Сколько 16-битных слов проверяет psram_selftest (256 байт).
inline constexpr uint32_t kSelftestWords = 128;

// Проверка записи и чтения первых 256 байт PSRAM. Возвращает число
// несовпавших слов, 0 - чип исправен.
uint32_t psram_selftest();

} // namespace rp2350::psram
