// SPDX-License-Identifier: MIT
#pragma once

// Навигатор на плате: место в PSRAM, опрос в цикле Core1 и каталог тома
// через FatFs для Media::list (общий с диалогом выбора файла конфигуратора).

#include <cstdint>

#include "devices/bdi/bdi.h" // PsramTakeFn
#include "devices/storage/fatfs.h"

#include "machine/nav/nav.h"

namespace machine::nav {

// Подъём на плате: место под навигатор в PSRAM (при загрузке, после
// bdi_reserve). false - PSRAM не хватило.
bool nav_reserve(devices::bdi::PsramTakeFn take);
// Цикл Core1: запрос со страницы обмена, пока Beta Disk поднят.
void nav_poll();

// Файл - образ (Kind::Image), если image(name, size); иначе Kind::File.
using ImageFn = bool (*)(const char* name, uint32_t size);

// Каталог path тома vol: том подключается с fs, если ещё не подключён.
// Скрытые, системные и имена с точки пропускаются. Возврат - число пунктов или -1.
int list_fat(uint8_t vol, const char* path, Item* out, int cap, FATFS& fs, ImageFn image);

} // namespace machine::nav
