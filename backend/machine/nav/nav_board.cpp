// SPDX-License-Identifier: MIT
// Навигатор образов на плате: каталоги носителей через FatFs, действия с
// дисководами - через Beta Disk, страница обмена - в цикле Core1.

#include <new>

#include "ff.h"

#include "platform/compiler.h"

#include "devices/bdi/bdi.h"
#include "devices/hal/host_signals.h"
#include "devices/hal/z80_dos.h"
#include "devices/storage/storage.h"
#include "devices/storage/volumes.h"

#include "machine/nav/nav.h"
#include "machine/nav/nav_fat.h"

namespace machine::nav {

using namespace devices;
namespace {

constexpr int kItems = 1024;

// Состояние - в PSRAM. Память последних - отдельно и не конструируется:
// переживает сброс платы.
struct State {
    Navigator nav;
    Place picked;
    FATFS fs[storage::kVolumeCount];
    FIL file; // файл запуска: с буфером сектора в стек не помещается
    Item items[kItems];
};

State* s_state = nullptr;
Memory* s_mem  = nullptr;

static_assert(kVolSd == storage::kVolumeCard && kVolUsb == storage::kVolumeUsb && kVolWifi == storage::kVolumeCount,
              "navigator volumes are FatFs volumes, then WIFI");
static_assert(kNameBytes > FF_LFN_BUF, "a navigator item holds the whole long name");

bool present(int vol) {
    return storage::volume_present(static_cast<uint8_t>(vol));
}

bool bdi_image(const char* name, uint32_t) {
    return bdi::bdi_image_name(name);
}

int list(int vol, const char* path, Item* out, int cap) {
    return list_fat(vol, path, out, cap, s_state->fs[vol], &bdi_image);
}

// Том подключается и здесь: из RECENT образ вставляют без захода в его каталог.
bool mount(int drive, const Place& p, bool read_only) {
    if (!storage::volume_attach(p.vol, &s_state->fs[p.vol])) return false;
    char full[3 + kPathBytes];
    cut(full, sizeof(full), {storage::volume_prefix(p.vol), p.path});
    return bdi::bdi_mount(drive, p.vol, full, read_only);
}

// Диск TR-DOS из отмеченных файлов каталога навигатора. Ответ -
// page::Result; файл, на котором сборка встала, - в bad.
uint8_t mount_set(int drive, const Navigator& nv, int& bad) {
    const uint8_t vol     = nv.where().vol;
    const char* const dir = nv.where().path;
    if (!bdi::bdi_set_begin(drive, vol)) return page::Fail;
    for (int i = 0; i < nv.count(); i++) {
        const Item& it = nv.item(i);
        if (!it.marked) continue;
        char full[3 + kPathBytes + 1 + kNameBytes];
        cut(full, sizeof(full), {storage::volume_prefix(vol), dir, dir[1] != 0 ? "/" : "", it.name});
        const bdi::SetAdd r = bdi::bdi_set_add(full, it.name, it.size);
        if (r != bdi::SetAdd::Ok) {
            bad = i;
            return r == bdi::SetAdd::NoFile ? page::NoFile : page::Fragments;
        }
    }
    char where[3 + kPathBytes];
    cut(where, sizeof(where), {storage::volume_prefix(vol), dir});
    bdi::bdi_set_end(where);
    return page::Ok;
}

uint8_t flags() {
    uint8_t f = 0;
    if (bdi::bdi_ext()) f |= page::kFlagExt;
    if (bdi::bdi_emulator_on()) f |= page::kFlagEmuOn;
    if (hal::host_reset_allowed()) f |= page::kFlagReset;
    if (bdi::bdi_emulator_waiting()) f |= page::kFlagWaiting;
    return f;
}

// Сброс - после ответа: ПЗУ навигатора успевает его прочесть и показать.
bool s_reset_after = false;

// Включение - сразу. Выключение: образы вынимаются сразу, эмулятор снимается
// на сбросе машины - без сброса её ВГ93 после работы платы висит.
uint8_t emulator(bool on) {
    if (!bdi::bdi_ext()) return page::Fail;
    if (on) {
        bdi::bdi_emulator_request(true);
        return page::Ok;
    }
    for (int d = 0; d < 4; ++d) {
        if (!bdi::bdi_eject(d)) return page::Fail;
    }
    bdi::bdi_emulator_request(false);
    if (!hal::host_reset_allowed()) return page::Wait;
    s_reset_after = true;
    return page::Reset;
}

// Файл запуска: длина, при len - кусок с at. Открывается на каждый кусок:
// между запросами навигатора носитель свободен.
int32_t read(const Place& p, uint32_t at, uint8_t* dst, uint32_t len) {
    if (!storage::volume_attach(p.vol, &s_state->fs[p.vol])) return -1;
    char full[3 + kPathBytes];
    cut(full, sizeof(full), {storage::volume_prefix(p.vol), p.path});
    FIL& f = s_state->file;
    if (f_open(&f, full, FA_READ) != FR_OK) return -1;
    const auto size = static_cast<int32_t>(f_size(&f));
    UINT got        = 0;
    const bool ok   = len == 0 || (f_lseek(&f, at) == FR_OK && f_read(&f, dst, len, &got) == FR_OK && got == len);
    f_close(&f);
    return ok ? size : -1;
}

uint8_t* data() {
    return hal::z80_nav_data();
}

// Отдельно от nav_reserve: конструктор навигатора - большой кадр стека.
SOUNDSINTH_NOINLINE void setup(uint8_t* mem) {
    s_state = new (mem) State;
    s_state->nav.init(s_state->items, kItems, s_mem, Media{&present, &list});
}

} // namespace

bool nav_reserve(bdi::PsramTakeFn take) {
    s_mem            = reinterpret_cast<Memory*>(take((sizeof(Memory) + 7u) & ~size_t{7}));
    uint8_t* const m = take(sizeof(State));
    if (s_mem == nullptr || m == nullptr) return false;
    setup(m);
    return true;
}

void nav_poll() {
    if (bdi::g_bdi_host == nullptr || s_state == nullptr) return;
    if (uint8_t* const page = hal::z80_nav_page(); page != nullptr) {
        serve(s_state->nav, s_state->picked, page, hal::z80_port_7ffd(),
              Board{&mount, &bdi::bdi_eject, &bdi::bdi_drive_name, &mount_set, &flags, &emulator, &read, &data, &bdi::bdi_drive_writable});
    }
    if (s_reset_after) {
        s_reset_after = false;
        hal::host_reset_request();
    }
}

int list_fat(int vol, const char* path, Item* out, int cap, FATFS& fs, ImageFn image) {
    if (!storage::volume_attach(static_cast<uint8_t>(vol), &fs)) return -1;
    char full[3 + kPathBytes];
    cut(full, sizeof(full), {storage::volume_prefix(static_cast<uint8_t>(vol)), path});
    DIR dir;
    FILINFO fi;
    if (f_opendir(&dir, full) != FR_OK) return -1;
    int n = 0;
    while (n < cap && f_readdir(&dir, &fi) == FR_OK && fi.fname[0] != 0) {
        if (fi.fname[0] == '.' || (fi.fattrib & (AM_HID | AM_SYS)) != 0) continue;
        const uint32_t size = static_cast<uint32_t>(fi.fsize);
        const Kind kind     = (fi.fattrib & AM_DIR) != 0 ? Kind::Dir : image(fi.fname, size) ? Kind::Image : Kind::File;
        Item& it            = out[n++];
        it                  = Item{kind, static_cast<uint8_t>(vol), true, {}, false, size};
        cut(it.name, sizeof(it.name), {fi.fname});
    }
    f_closedir(&dir);
    return n;
}

} // namespace machine::nav
