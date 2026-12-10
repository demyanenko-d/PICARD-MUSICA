// SPDX-License-Identifier: MIT
#include "devices/storage/volumes.h"

#include "platform/compiler.h"

#include "devices/storage/partition.h"
#include "devices/storage/storage.h"

namespace devices::storage {

namespace {

FATFS* s_fs[FF_VOLUMES];                              // смонтированный объект тома
uint32_t s_sectors[FF_VOLUMES], s_serial[FF_VOLUMES]; // носитель на монтировании

constexpr hal::Medium kMedium[kVolumeCount] = {hal::Medium::Card, hal::Medium::Usb};

} // namespace

hal::Medium volume_medium(uint8_t drive) {
    return kMedium[drive];
}

// Отдельной функцией: FIL вызова и FILINFO обхода каталога у того, кто
// зовёт, в одном кадре стека не помещаются в предел.
SOUNDSINTH_NOINLINE int file_extents(uint8_t drive, const char* path, hal::MediaExtent* out, int max, FileMapWord* map, uint32_t& size, uint8_t* head,
                                     uint32_t head_bytes) {
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) return 0;
    UINT got = 0;
    if (head != nullptr) f_read(&f, head, head_bytes, &got);
    map[0]              = file_map_words(max);
    f.cltbl             = map;
    const bool chain    = f_lseek(&f, CREATE_LINKMAP) == FR_OK;
    size                = static_cast<uint32_t>(f_size(&f));
    const FATFS& fs     = *f.obj.fs;
    const uint32_t base = fat_volume_base(drive) + static_cast<uint32_t>(fs.database);
    int n               = 0;
    for (const FileMapWord* p = map + 1; chain && *p != 0 && n < max; p += 2, n++) {
        out[n] = hal::MediaExtent{base + static_cast<uint32_t>((p[1] - 2u) * fs.csize), static_cast<uint32_t>(p[0] * fs.csize)};
    }
    f_close(&f);
    return chain ? n : -1;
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
bool volume_refresh(uint8_t drive) {
    if (drive >= FF_VOLUMES || s_fs[drive] == nullptr) return false;
    FATFS* const m = s_fs[drive];
    if (m->wflag == 0) m->winsect = static_cast<LBA_t>(0) - 1u;
    m->free_clst = 0xFFFFFFFFu;
    return true;
}

bool volume_attach(uint8_t drive, FATFS* fs) {
    if (drive >= FF_VOLUMES) return false;
    if (volume_refresh(drive)) return true;
    if (f_mount(fs, volume_prefix(drive), 1) != FR_OK) {
        f_mount(nullptr, volume_prefix(drive), 0);
        return false;
    }
    s_fs[drive] = fs;
    return true;
}

bool volume_mounted(uint8_t drive) {
    return drive < FF_VOLUMES && s_fs[drive] != nullptr;
}

void volume_detach(uint8_t drive) {
    if (drive >= FF_VOLUMES || s_fs[drive] == nullptr) return;
    f_mount(nullptr, volume_prefix(drive), 0);
    s_fs[drive] = nullptr;
}

} // namespace devices::storage
