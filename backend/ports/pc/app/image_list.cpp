// SPDX-License-Identifier: MIT
// Список файлов образа диска через FatFs (--list-image).

#include <cmath> // до <windows.h>: иначе его макросы ломают corecrt_math.h
#include <cstdio>

// ff.h на MSVC сам подключает <windows.h> внутри своего extern "C", что
// ломает C++-перегрузки из него. Подключаем заранее, снаружи.
#include <windows.h>

#include "ff.h"
#include "pc/fatfs_disk.h"

#include "app.h"

namespace pc::app {

namespace {

// Диагностика: смонтировать образ через FatFs и рекурсивно перечислить
// файлы с размерами - тот же путь доступа к файлам, что у formats/mod и
// остальных загрузчиков, только на PC вместо SD-карты файл-образ.
void walk_dir(const char* path) {
    DIR dir;
    if (f_opendir(&dir, path) != FR_OK) {
        std::fprintf(stderr, "could not open the directory %s\n", path);
        return;
    }
    for (;;) {
        FILINFO fno;
        if (f_readdir(&dir, &fno) != FR_OK || fno.fname[0] == '\0') {
            break;
        }
        char full[512];
        std::snprintf(full, sizeof(full), "%s/%s", path, fno.fname);
        if (fno.fattrib & AM_DIR) {
            walk_dir(full);
        } else {
            std::printf("%10lu  %s\n", static_cast<unsigned long>(fno.fsize), full);
        }
    }
    f_closedir(&dir);
}

} // namespace

void list_image(const char* image_path) {
    if (!pc::mount_disk_image(image_path)) {
        std::fprintf(stderr, "could not open the image file %s\n", image_path);
        return;
    }
    static FATFS fs;
    const FRESULT res = f_mount(&fs, "", 1);
    if (res != FR_OK) {
        std::fprintf(stderr, "f_mount(%s) failed: code %d\n", image_path, static_cast<int>(res));
        return;
    }
    walk_dir("");
}

} // namespace pc::app
