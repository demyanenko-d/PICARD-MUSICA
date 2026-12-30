// SPDX-License-Identifier: MIT
#include "machine/config/config_service.h"

#include <cstring>
#include <iterator>
#include <new>

#include "ff.h"

#include "platform/boot_mode.h"
#include "platform/compiler.h"
#include "platform/config_flash.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "devices/storage/volumes.h"

#include "machine/config/config_ini.h"
#include "machine/config/config_store.h"
#include "machine/config/rom_areas.h"

namespace machine::config {
namespace {

constexpr const char* kSetPath = "set_config.txt";
constexpr const char* kSetDone = "set_config.done";
constexpr const char* kGetPath = "get_config.txt";
constexpr const char* kGetDone = "get_config.done";

// Приглашение в конфигуратор. Лежит в корне, содержимое не смотрится -
// важно само наличие. Снимается при осознанном выходе из конфигуратора, а
// не при входе: машина, которая до меню не дошла, обязана попасть в него и
// со второй попытки.
constexpr const char* kGuiPath = "open.gui";

// Короче этого файл считается недоделанным: пустой или обрезанный
// set_config.txt не должен сходить за настройки.
constexpr uint32_t kMinSetBytes = 10;

constexpr uint32_t kTextBytes = kIniBytesMax;
static_assert(kStoreBlockBytes + kTextBytes + sizeof(FATFS) <= soundsinth::memory::kConfigBytes, "the scratch holds the block, the text and the volume state");
static_assert((kStoreBlockBytes + kTextBytes) % alignof(FATFS) == 0, "the volume state is placed aligned after the block and the text");
// rom_stage_apply пишет гранулу ПЗУ в буфер блока.
static_assert(platform::kRomSectorBytes <= kStoreBlockBytes, "a ROM granule fits the block buffer");

Settings s_settings;
// Правленые конфигуратором геймпады, в памяти setup; nullptr - не правили.
const uint8_t* s_pads_edit = nullptr;
const uint8_t* s_bt_edit   = nullptr;

// Переименовать, снеся прежний результат: второй запуск с той же картой
// иначе упёрся бы в существующее имя.
bool rename_over(const char* from, const char* to) {
    f_unlink(to);
    return f_rename(from, to) == FR_OK;
}

// Прочитать файл целиком. Возвращает длину, ноль - не годится.
uint32_t read_text(const char* path, char* text, uint32_t cap) {
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) return 0;
    const FSIZE_t size = f_size(&f);
    if (size < kMinSetBytes || size >= cap) {
        f_close(&f);
        return 0;
    }
    UINT got        = 0;
    const FRESULT r = f_read(&f, text, static_cast<UINT>(size), &got);
    f_close(&f);
    if (r != FR_OK || got != size) return 0;
    return got;
}

bool write_text(const char* path, const char* text, uint32_t len) {
    FIL f;
    if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    UINT put        = 0;
    const FRESULT r = f_write(&f, text, len, &put);
    // Закрытие обновляет каталог: без проверки файл оставался бы нулевой
    // длины, а мы считали бы его записанным.
    const bool closed = f_close(&f) == FR_OK;
    return r == FR_OK && put == len && closed;
}

// Засечка этапа загрузки, мс.
struct StopwatchMs {
    uint32_t t0 = platform::mono_us();
    uint32_t ms() const { return (platform::mono_us() - t0) / 1000u; }
};

// Шаги config_boot встроены: стек Core0 до планировщика 4 КБ, лишние
// кадры над f_* нежелательны.

// Приглашение конфигуратора и разбор set_config.txt. true - настройки
// изменились.
SOUNDSINTH_ALWAYS_INLINE bool apply_set_file(char* text, BootReport& rep, bool drop_invite) {
    // Приглашение снимается по запросу конфигуратора до проверки:
    // gui_invite видит уже снятое.
    if (drop_invite) f_unlink(kGuiPath);
    FILINFO gui;
    rep.gui_invite = f_stat(kGuiPath, &gui) == FR_OK;

    const StopwatchMs t;
    const uint32_t len = read_text(kSetPath, text, kTextBytes);
    rep.set_ms         = t.ms();
    if (len == 0) return false;
    const IniResult r = ini_parse(text, len, s_settings);
    rep.applied       = r.applied;
    rep.unknown       = r.unknown;
    rep.bad           = r.bad;
    rep.file_applied  = true;
    rep.file_kept     = !rename_over(kSetPath, kSetDone);
    return r.applied != 0;
}

SOUNDSINTH_ALWAYS_INLINE void save_to_flash(const uint8_t* page0, const uint8_t* page1, uint8_t* page, BootReport& rep) {
    const StopwatchMs t;
    const NextWrite next = store_next(page0, page1);
    // Геймпады и Bluetooth в Settings не входят: переносятся из нынешнего блока.
    uint32_t pad_bytes      = 0;
    const uint8_t* pads     = store_pads(page0, page1, &pad_bytes);
    uint32_t bt_bytes       = 0;
    const uint8_t* const bt = store_bt(page0, page1, &bt_bytes);
    block_build(page, s_settings, next.counter, pads, pad_bytes, bt, bt_bytes);
    rep.slot          = static_cast<uint8_t>(next.slot);
    rep.flash_written = platform::config_flash_write(next.slot, page, kStoreBlockBytes);
    rep.flash_ms      = t.ms();
}

// get_config.txt заполняется, только если пользователь его положил.
SOUNDSINTH_ALWAYS_INLINE void write_get_file(char* text, BootReport& rep) {
    const StopwatchMs t_write;
    FILINFO info;
    if (f_stat(kGetPath, &info) != FR_OK) return;
    const uint32_t len = ini_render(s_settings, text, kTextBytes);
    const bool written = len != 0 && len < kTextBytes && write_text(kGetPath, text, len);
    rep.save_write_ms  = t_write.ms();
    if (!written) return;
    const StopwatchMs t_rename;
    rep.file_saved     = rename_over(kGetPath, kGetDone);
    rep.save_rename_ms = t_rename.ms();
}

} // namespace

const Settings& settings() {
    return s_settings;
}

void settings_set(const Settings& s) {
    s_settings = s;
}

const uint8_t* pads_stored(uint32_t* bytes_out) {
    return store_pads(platform::config_flash_view(0), platform::config_flash_view(1), bytes_out);
}

const uint8_t* pads_to_save(uint32_t& bytes_out) {
    bytes_out = kPadStoreBytes;
    return s_pads_edit != nullptr ? s_pads_edit : pads_stored(&bytes_out);
}

void pads_edit_set(const uint8_t* pads) {
    s_pads_edit = pads;
}

const uint8_t* bt_stored(uint32_t* bytes_out) {
    return store_bt(platform::config_flash_view(0), platform::config_flash_view(1), bytes_out);
}

const uint8_t* bt_to_save(uint32_t& bytes_out) {
    bytes_out = kBtStoreBytes;
    return s_bt_edit != nullptr ? s_bt_edit : bt_stored(&bytes_out);
}

void bt_edit_set(const uint8_t* bt) {
    s_bt_edit = bt;
}

BootReport config_boot(soundsinth::memory::TrackScratch& scratch) {
    BootReport rep;

    const uint8_t* const page0 = platform::config_flash_view(0);
    const uint8_t* const page1 = platform::config_flash_view(1);
    const int cur              = store_pick(page0, page1);
    rep.flash_valid            = cur >= 0;
    if (cur >= 0) block_read(cur == 0 ? page0 : page1, s_settings);

    // Запрос прошлой загрузки. Флеш конфигуратор записал сам, перед
    // перезагрузкой; карту правит эта загрузка.
    platform::BootRequest req;
    const bool have_request = platform::boot_request_take(req);
    rep.from_configurator   = have_request && req.saved;
    rep.configurator        = have_request && req.configurator;

    // Блок для записи и текст файла - в буфере Scratch::Config: своей
    // памяти им не надо, живут они одну загрузку.
    uint8_t* const buf = soundsinth::memory::scratch_take(scratch, soundsinth::memory::Scratch::Config, soundsinth::memory::kConfigBytes);
    if (buf == nullptr) return rep; // места нет: остаётся то, что пришло из флеша
    uint8_t* const page = buf;
    char* const text    = reinterpret_cast<char*>(buf + kStoreBlockBytes);
    // Состояние тома тоже не на стеке: у Core0 до планировщика 4 КБ, а
    // FATFS занимает больше полукилобайта.
    FATFS& fs = *new (buf + kStoreBlockBytes + kTextBytes) FATFS();

    // Образы ПЗУ, выбранные в конфигураторе: буфер блока ещё свободен под
    // гранулу.
    rom_stage_apply(page);

    // Карта своя: банк монтирует том позже и для себя.
    const StopwatchMs t_mount;
    const bool mounted = devices::storage::volume_attach(devices::storage::kVolumeCard, &fs);
    rep.mount_ms       = t_mount.ms();

    const bool changed = mounted && apply_set_file(text, rep, have_request && req.drop_open_gui);

    // Блока не было вовсе или файл что-то поменял - сохраняем.
    if (!rep.flash_valid || changed) save_to_flash(page0, page1, page, rep);

    if (mounted) write_get_file(text, rep);
    // Память под FATFS сейчас уйдёт арене: том снять.
    const StopwatchMs t_umount;
    devices::storage::volume_detach(devices::storage::kVolumeCard);
    if (mounted) rep.unmount_ms = t_umount.ms();

    soundsinth::memory::scratch_leave(scratch, soundsinth::memory::Scratch::Config);
    return rep;
}

} // namespace machine::config
