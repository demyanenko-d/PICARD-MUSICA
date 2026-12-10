// SPDX-License-Identifier: MIT
#pragma once

// Каталог тома через FatFs для Media::list навигатора: общий для навигатора
// образов Beta Disk и диалога выбора файла конфигуратора.

#include <cstdint>

#include "devices/storage/fatfs.h"

#include "machine/nav/nav.h"

namespace machine::nav {

// Файл - образ (Kind::Image), если image(name, size); иначе Kind::File.
using ImageFn = bool (*)(const char* name, uint32_t size);

// Каталог path тома vol: том подключается с fs, если ещё не подключён.
// Скрытые, системные и имена с точки пропускаются. Возврат - число пунктов или -1.
int list_fat(int vol, const char* path, Item* out, int cap, FATFS& fs, ImageFn image);

} // namespace machine::nav
