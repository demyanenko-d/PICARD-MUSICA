// SPDX-License-Identifier: MIT
#pragma once

// Сведения о плате для экрана конфигуратора. Реализует порт.

#include <cstdint>

namespace platform {

struct BoardInfo {
    uint8_t chip_revision;
    uint32_t sys_hz;
    uint32_t flash_bytes;
    uint32_t flash_id; // JEDEC: производитель, тип, ёмкость; 0 - не прочитан
    uint32_t psram_bytes;
    uint32_t psram_sck_hz; // частота PSRAM по нынешнему таймингу
    uint8_t psram_rxdelay; // сдвиг выборки, полупериоды системной частоты
};

BoardInfo board_info();

// Прочитать ID флеша. Раз при загрузке, до PSRAM: команда флешу выводит
// QMI из XIP, окно PSRAM ставится после неё.
void board_flash_id_read();

} // namespace platform
