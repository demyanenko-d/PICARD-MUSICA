// SPDX-License-Identifier: MIT
#pragma once

// Образы ПЗУ во флеше платы: ПЗУ DivMMC, два своих ПЗУ Пентагона, ударные
// YM2608. Платформа хранит области и оглавление, здесь - что в оглавлении
// и годна ли область.
//
// Запись оглавления: подпись, длина, CRC32 образа и имя файла, из которого
// он прошит. Область годна, когда запись стоит и сумма образа сходится:
// обрыв записи посередине оставляет область негодной, а не битой.
//
// Прошивает пользователь в конфигураторе: выбранный файл ложится в зону
// PSRAM, переживающую перезагрузку (kRomStageOffset), SAVE ставит на зону
// подпись, и следующая загрузка до второго ядра пишет флеш.

#include <cstdint>

#include "platform/config_flash.h"

namespace machine::config {

using platform::RomArea;

inline constexpr uint32_t kRomNameMax = 51;

// Имя области для журнала.
const char* rom_area_title(RomArea a);

// Образ годной области; nullptr - не прошита или сумма не сходится.
// Считает CRC32 всей области.
const uint8_t* rom_image(RomArea a);
// Имя прошитого файла без проверки суммы; "" - записи нет.
const char* rom_name(RomArea a);

// Зона PSRAM под образы: zone - kRomStageBytes мимо кэша, nullptr - PSRAM
// нет или неисправна, прошивать нечем.
void rom_stage_attach(uint8_t* zone);
bool rom_stage_ready();
// Место под образ области a, rom_area_bytes(a) байт.
uint8_t* rom_stage_data(RomArea a);
// Образ области a лежит в rom_stage_data(a): запомнить имя и сумму.
void rom_stage_put(RomArea a, const char* name);
// Имя ждущего записи образа; nullptr - нет такого.
const char* rom_stage_name(RomArea a);
// Есть ли что записывать.
bool rom_stage_pending();
// Подпись на зону: следующая загрузка запишет. Перед перезагрузкой по SAVE.
void rom_stage_commit();
// Забыть выбранное (вход в конфигуратор, выход без сохранения).
void rom_stage_drop();
// При загрузке, до второго ядра: подписанная зона - во флеш, подпись
// снимается. sector - буфер kRomSectorBytes в SRAM: из PSRAM флеш не пишется.
void rom_stage_apply(uint8_t* sector);

} // namespace machine::config
