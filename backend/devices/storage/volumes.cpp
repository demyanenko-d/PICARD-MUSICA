// SPDX-License-Identifier: MIT
#include "devices/storage/volumes.h"

#include "platform/compiler.h"

#include "devices/storage/partition.h"
#include "devices/storage/storage.h"

namespace devices::storage {

namespace {

FATFS* s_fs[kVolumeCount];        // смонтированный объект тома
FATFS* s_mounting[kVolumeCount];  // объект тома внутри f_mount в volume_attach
uint32_t s_sectors[kVolumeCount]; // носитель на монтировании
uint32_t s_serial[kVolumeCount];

constexpr hal::Medium kMedium[kVolumeCount] = {hal::Medium::Card, hal::Medium::Usb};

// Первый кластер данных FAT: номера 0 и 1 заняты служебными записями.
constexpr uint32_t kFirstDataCluster = 2;

} // namespace

hal::Medium volume_medium(uint8_t drive) {
    return kMedium[drive];
}

// Отдельной функцией: FIL вызова и FILINFO обхода каталога у того, кто
// зовёт, в одном кадре стека не помещаются в предел.
SOUNDSINTH_NOINLINE int file_extents(uint8_t drive, const char* path, hal::MediaExtent* out, int max, FileMapWord* map, uint32_t* size_out, uint8_t* head,
                                     uint32_t head_bytes) {
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) return kExtentsNoFile;
    UINT got = 0;
    if (head != nullptr) f_read(&f, head, head_bytes, &got);
    map[0]              = file_map_words(max);
    f.cltbl             = map;
    const bool chain    = f_lseek(&f, CREATE_LINKMAP) == FR_OK;
    *size_out           = static_cast<uint32_t>(f_size(&f));
    const FATFS& fs     = *f.obj.fs;
    const uint32_t base = fat_volume_base(drive) + static_cast<uint32_t>(fs.database);
    int n               = 0;
    for (const FileMapWord* p = map + 1; chain && *p != 0 && n < max; p += 2, n++) {
        out[n] = hal::MediaExtent{base + static_cast<uint32_t>((p[1] - kFirstDataCluster) * fs.csize), static_cast<uint32_t>(p[0] * fs.csize)};
    }
    f_close(&f);
    return chain ? n : kExtentsOverflow;
}

bool volume_present(uint8_t drive) {
    return hal::media_state(kMedium[drive]).present;
}

void volume_remember_medium(uint8_t drive) {
    const hal::MediaState& m = hal::media_state(kMedium[drive]);
    s_sectors[drive]         = m.sectors;
    s_serial[drive]          = m.serial;
}

bool volume_same_medium(uint8_t drive) {
    const hal::MediaState& m = hal::media_state(kMedium[drive]);
    return m.sectors == s_sectors[drive] && m.serial == s_serial[drive];
}

// Том уже смонтирован: окно FatFs - копия сектора с прошлого обращения, а
// машина через эмулятор карты и CHECK DISK SD-CARD сырой записью могли его
// переписать. Чистое окно сбрасывается (сектор перечитается), число
// свободных кластеров - неизвестно; иначе сброс окна или FSINFO вернул бы
// на носитель старый сектор FAT.
// Значения FatFs: окна нет (сектор перечитается), свободных кластеров - неизвестно.
constexpr LBA_t kFatFsNoWindow    = static_cast<LBA_t>(0) - 1u;
constexpr DWORD kFatFsFreeUnknown = 0xffffffffu;

bool volume_refresh(uint8_t drive) {
    if (s_fs[drive] == nullptr) return false;
    FATFS* const m = s_fs[drive];
    if (m->wflag == 0) m->winsect = kFatFsNoWindow;
    m->free_clst = kFatFsFreeUnknown;
    return true;
}

bool volume_attach(uint8_t drive, FATFS* fs) {
    if (volume_mounted(drive)) {
        (void)volume_refresh(drive);
        return true;
    }
    // Объект другого тома не берётся: f_mount сменил бы ему pdrv, а FatFs
    // оставил бы тот том на нём же - пути "1:" пошли бы на носитель тома 0.
    for (const FATFS* other : s_fs) {
        if (other == fs) return false;
    }
    s_mounting[drive] = fs;
    const bool ok     = f_mount(fs, volume_prefix(drive), 1) == FR_OK;
    s_mounting[drive] = nullptr;
    if (!ok) {
        f_mount(nullptr, volume_prefix(drive), 0);
        return false;
    }
    s_fs[drive] = fs;
    return true;
}

FATFS* volume_fs(uint8_t drive) {
    return s_fs[drive] != nullptr ? s_fs[drive] : s_mounting[drive];
}

bool volume_mounted(uint8_t drive) {
    return s_fs[drive] != nullptr;
}

void volume_detach(uint8_t drive) {
    if (s_fs[drive] == nullptr) return;
    f_mount(nullptr, volume_prefix(drive), 0);
    s_fs[drive] = nullptr;
}

} // namespace devices::storage
