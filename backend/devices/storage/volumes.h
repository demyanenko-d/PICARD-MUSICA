// SPDX-License-Identifier: MIT
#pragma once

// Тома FatFs после загрузки: карта и флешка. Регистрирует том
// первый, кому он нужен, своим FATFS; остальные ходят по уже
// зарегистрированному: повторная регистрация сломала бы открытые файлы
// первого (банк с карты держит свой файл открытым всё время работы).

#include <cstdint>

#include "devices/storage/fatfs.h"

#include "devices/hal/media.h"

namespace devices::storage {

inline constexpr uint8_t kVolumeCard  = 0;
inline constexpr uint8_t kVolumeUsb   = 1;
inline constexpr uint8_t kVolumeCount = hal::kMediumCount; // том на носитель
static_assert(kVolumeCount <= FF_VOLUMES, "a FatFs volume per medium");

// Во всех функциях тома drive < kVolumeCount - обязанность вызывающего.

// Том drive: уже есть - true сразу; иначе зарегистрировать с fs и
// смонтировать. false - на носителе нет FAT, регистрация снята.
bool volume_attach(uint8_t drive, FATFS* fs);
// Том уже смонтирован - освежить его, иначе false.
bool volume_refresh(uint8_t drive);
void volume_detach(uint8_t drive);
// Том смонтирован кем-то: снимать его может только тот, кто монтировал.
bool volume_mounted(uint8_t drive);
// Объект тома, который монтируется или уже смонтирован; nullptr - никакой.
// Его окно свободно в disk_initialize: FatFs сбрасывает его после поиска.
FATFS* volume_fs(uint8_t drive);

// Путь тома: "0:" или "1:", kVolumePrefixBytes знаков.
inline constexpr uint32_t kVolumePrefixBytes = 2;
inline const char* volume_prefix(uint8_t drive) {
    return drive == kVolumeCard ? "0:" : "1:";
}

// Правило "том 0 - карта, том 1 - флешка" живёт здесь: потребители не
// переводят номер сами.
hal::Medium volume_medium(uint8_t drive);

// Карта кластеров FatFs: слово и сколько слов на max участков.
using FileMapWord = DWORD;
constexpr uint32_t file_map_words(int32_t max) {
    return 2u + 2u * static_cast<uint32_t>(max);
}
// Участки файла path тома drive (том подключён) в out: их число,
// kExtentsNoFile или kExtentsOverflow. map - file_map_words(max) слов под
// карту кластеров. size_out - длина файла; head - первые head_bytes байт
// (nullptr - не нужны).
inline constexpr int kExtentsNoFile   = 0;  // файл не открылся
inline constexpr int kExtentsOverflow = -1; // участков больше max
int file_extents(uint8_t drive, const char* path, hal::MediaExtent* out, int max, FileMapWord* map, uint32_t* size_out, uint8_t* head, uint32_t head_bytes);
// Носитель тома вставлен (у карты - по арбитру).
bool volume_present(uint8_t drive);
// Носитель тома запомнить (монтирование, disk_initialize) и сверить:
// другая карта или флешка под тем же диском - ёмкость или номер иные.
void volume_remember_medium(uint8_t drive);
bool volume_same_medium(uint8_t drive);

} // namespace devices::storage
