// SPDX-License-Identifier: MIT
// Настройки платы: два блока во флеше и текстовый файл с карты.
//
// Проверяется то, ради чего механизм и сделан: обрыв записи не уносит
// прежние настройки, износ ложится на оба блока по очереди, а файл с
// опечаткой применяется в остальной части.

#include "testing.h"

#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

#include "machine/config/config.h"
#include "machine/config/config_fields.h"
#include "machine/config/config_ini.h"
#include "setup/pages/menu.h"
#include "machine/config/config_page.h"
#include "setup/ui/term_draw.h"
#include "setup/ui/tool_screen.h"
#include "setup/tools/info_view.h"
#include "setup/tools/tool_pads.h"
#include "setup/tools/tool_wifi.h"
#include "machine/config/config_store.h"
#include "machine/config/rom_areas.h"
#include "core/memory/psram_store.h"
#include "util/crc32.h"
#include "core/memory/track_memory.h"
#include "setup/tools/tool_bt.h"
#include "setup/tools/tools_service.h"

using namespace machine::config;
using namespace setup;
using namespace setup::ui;
using namespace setup::pages;
using namespace setup::tools;

// Часы теста (test_sd_spi_emu.cpp): экраны TOOLS перерисовываются по ним.
extern uint32_t g_test_time_us;

namespace {

// Стёртый блок флеша - одни единицы.
void erase(uint8_t* page) {
    std::memset(page, 0xff, kStoreBlockBytes);
}

Settings other_than_default() {
    const Settings def;
    Settings s;
    s.disksys             = static_cast<uint8_t>(DiskSys::TrDos);
    s.zcontroller         = static_cast<uint8_t>(Media::Sd);
    s.usb_mouse           = static_cast<uint8_t>(!def.usb_mouse);
    s.usb_gamepad         = static_cast<uint8_t>(!def.usb_gamepad);
    s.reset_signal        = static_cast<uint8_t>(!def.reset_signal);
    s.mouse_speed         = 9;
    s.keyboard_layout     = static_cast<uint8_t>(Layout::Picard);
    s.mod_left_alt        = static_cast<uint8_t>(ModRole::SymbolShift);
    s.mouse_swap_buttons  = 1;
    s.divmmc_card1        = static_cast<uint8_t>(Media::Usb);
    s.auto_volume         = 1;
    s.volume              = 4;
    s.joy_8bit            = 1;
    s.joy_keys[3][1]      = 0x1a; // W вторым к стрелке вверх
    s.joy_keys[5][0]      = 0x1d; // Z на второй огонь
    s.stop_music_on_reset = static_cast<uint8_t>(!def.stop_music_on_reset);
    s.divmmc_card2        = static_cast<uint8_t>(Media::Sd);
    return s;
}

bool same(const Settings& a, const Settings& b) {
    return std::memcmp(&a, &b, sizeof(Settings)) == 0;
}

void test_store_empty_flash() {
    uint8_t p0[kStoreBlockBytes], p1[kStoreBlockBytes];
    erase(p0);
    erase(p1);

    CHECK_EQ(block_inspect(p0).valid, false);
    CHECK_EQ(store_pick(p0, p1), -1);

    // Годных блоков нет: первая запись идёт в нулевой, счётчик с единицы.
    const NextWrite first = store_next(p0, p1);
    CHECK_EQ(first.slot, 0);
    CHECK_EQ(first.counter, 1u);
}

void test_store_alternates_and_survives_torn_write() {
    uint8_t p0[kStoreBlockBytes], p1[kStoreBlockBytes];
    erase(p0);
    erase(p1);

    Settings a;
    a.mouse_speed = 5;
    NextWrite w   = store_next(p0, p1);
    block_build(p0, a, w.counter, nullptr);

    // Второй записью занимается соседний блок, счётчик на единицу больше.
    Settings b = other_than_default();
    w          = store_next(p0, p1);
    CHECK_EQ(w.slot, 1);
    CHECK_EQ(w.counter, 2u);
    block_build(p1, b, w.counter, nullptr);

    CHECK_EQ(store_pick(p0, p1), 1);
    Settings got;
    CHECK(block_read(p1, got));
    CHECK(same(got, b));

    // Третья запись возвращается в нулевой: износ ложится на оба.
    w = store_next(p0, p1);
    CHECK_EQ(w.slot, 0);
    CHECK_EQ(w.counter, 3u);

    // Обрыв записи: свежий блок испорчен, прежний цел и берётся он.
    p1[kPayloadOffset + 2u] ^= 0x5au;
    CHECK_EQ(block_inspect(p1).valid, false);
    CHECK_EQ(store_pick(p0, p1), 0);
    CHECK(block_read(p0, got));
    CHECK(same(got, a));
    // И следующая запись идёт в испорченный, а не в единственный целый.
    w = store_next(p0, p1);
    CHECK_EQ(w.slot, 1);
    CHECK_EQ(w.counter, 2u);
}

void test_store_rejects_foreign_format() {
    uint8_t p0[kStoreBlockBytes];
    erase(p0);
    block_build(p0, Settings{}, 7u, nullptr);
    CHECK(block_inspect(p0).valid);

    // Номер формата поднялся - блок чужой, настройки из него не берутся.
    const uint16_t alien = kFormatVersion + 1u;
    std::memcpy(p0 + offsetof(StoreHeader, format), &alien, sizeof(alien));
    CHECK_EQ(block_inspect(p0).valid, false);
}

void test_store_counter_wraps() {
    uint8_t p0[kStoreBlockBytes], p1[kStoreBlockBytes];
    // Счётчик перевернулся: следующий после 0xFFFFFFFF - ноль, и он свежее.
    block_build(p0, Settings{}, 0xffffffffu, nullptr);
    block_build(p1, Settings{}, 0u);
    CHECK_EQ(store_pick(p0, p1), 1);
}

void test_ini_round_trip() {
    const Settings src = other_than_default();
    char text[kIniBytesMax];
    const uint32_t len = ini_render(src, text, sizeof(text));
    CHECK(len > 0 && len < sizeof(text));

    Settings back;
    const IniResult r = ini_parse(text, len, back);
    CHECK_EQ(r.unknown, 0u);
    CHECK_EQ(r.bad, 0u);
    CHECK(same(back, src));
}

void test_ini_ignores_spaces_and_junk() {
    Settings s;
    const std::string text = "; comment\n"
                             "  DISKSYS = NONE  \n"
                             "\tmouse_speed\t=\t12\n"
                             "DIVMMC_CARD1=usb\n"
                             "MOD_RIGHT_SHIFT=symbol\n"
                             "GS=off\n";
    const IniResult r      = ini_parse(text.c_str(), static_cast<uint32_t>(text.size()), s);
    CHECK_EQ(r.applied, 5u);
    CHECK_EQ(r.unknown, 0u);
    CHECK_EQ(r.bad, 0u);
    CHECK_EQ(s.disksys, static_cast<uint8_t>(DiskSys::None));
    CHECK_EQ(s.mouse_speed, 12);
    CHECK_EQ(s.divmmc_card1, static_cast<uint8_t>(Media::Usb));
    CHECK_EQ(s.gs, 0);
    CHECK_EQ(s.mod_right_shift, static_cast<uint8_t>(ModRole::SymbolShift));
    // Чего в файле нет, осталось умолчанием.
    CHECK_EQ(s.zcontroller, Settings{}.zcontroller);
}

void test_ini_bad_lines_do_not_cancel_the_rest() {
    Settings s;
    const std::string text = "WHAT_IS_THIS=1\n"                // ключ не из таблицы
                             "MOUSE_SPEED=999\n"               // за пределами
                             "USB_MOUSE=maybe\n"               // не признак
                             "a line without an equals sign\n" // молча пропускается
                             "USB_GAMEPAD=0\n";
    const IniResult r = ini_parse(text.c_str(), static_cast<uint32_t>(text.size()), s);
    CHECK_EQ(r.applied, 1u);
    CHECK_EQ(r.unknown, 1u);
    CHECK_EQ(r.bad, 2u);
    CHECK_EQ(s.usb_gamepad, 0);
    CHECK_EQ(s.mouse_speed, kMouseSpeedUnit);
    CHECK_EQ(s.usb_mouse, Settings{}.usb_mouse);
}

// Снятые ключи - ключи сборки: в старом файле они незнакомые и ничего не
// меняют.
void test_ini_removed_keys() {
    Settings s;
    const std::string old = "BEEPER=2BIT\nLIVE_MIDI=WIRE\nGS_FX_SEPARATE=1\nNMI_BUTTON=1\nSOUNDRIVE=1\n";
    const IniResult r     = ini_parse(old.c_str(), static_cast<uint32_t>(old.size()), s);
    CHECK_EQ(r.applied, 0u);
    CHECK_EQ(r.unknown, 5u);
    // Covox и Soundrive - один ключ, разряд на устройство.
    const std::string dac = "COVOX=COVOX+SD\n";
    CHECK_EQ(ini_parse(dac.c_str(), static_cast<uint32_t>(dac.size()), s).applied, 1u);
    CHECK_EQ(s.dac, static_cast<uint8_t>(Dac::Both));
    std::string text(ini_render(s, nullptr, 0) + 1u, '\0');
    ini_render(s, text.data(), static_cast<uint32_t>(text.size()));
    CHECK(text.find("BEEPER") == std::string::npos);
    CHECK(text.find("LIVE_MIDI") == std::string::npos);
    CHECK(text.find("GS_FX_SEPARATE") == std::string::npos);
    CHECK(text.find("NMI_BUTTON") == std::string::npos);
}

void test_ini_render_measures_when_it_does_not_fit() {
    const Settings s;
    const uint32_t need = ini_render(s, nullptr, 0);
    CHECK(need > 0);
    CHECK(need < kIniBytesMax);
    char small[8] = {};
    CHECK_EQ(ini_render(s, small, sizeof(small)), need);
}

// Настройки из блока приходят от чужой прошивки: значения приводятся к
// допустимым, а не применяются как есть.
void test_keyboard_off_is_a_layout() {
    Settings s;
    s.keyboard_layout = static_cast<uint8_t>(Layout::Picard);
    CHECK(keyboard_enabled(s));
    const char text[] = "KEYBOARD_LAYOUT=none";
    const IniResult r = ini_parse(text, static_cast<uint32_t>(sizeof(text) - 1u), s);
    CHECK_EQ(r.applied, 1u);
    CHECK(!keyboard_enabled(s));
}

void test_clamp() {
    uint8_t p0[kStoreBlockBytes];
    Settings wild;
    wild.mouse_speed     = 200;
    wild.disksys         = 9;
    wild.divmmc_card1    = 5;
    wild.mod_left_ctrl   = 77;
    wild.keyboard_layout = 99;
    block_build(p0, wild, 1u);

    Settings got;
    CHECK(block_read(p0, got));
    CHECK_EQ(got.mouse_speed, kMouseSpeedMax);
    CHECK_EQ(got.disksys, static_cast<uint8_t>(DiskSys::None));
    CHECK_EQ(got.divmmc_card1, static_cast<uint8_t>(Media::None));
    CHECK_EQ(got.mod_left_ctrl, static_cast<uint8_t>(ModRole::None));
    // Чужая раскладка - наша, а не выключенная клавиатура: выключать её
    // из-за чужого номера пользователь не просил.
    CHECK_EQ(got.keyboard_layout, static_cast<uint8_t>(Layout::Picard));

    // Флаги и числа - все по таблице ключей.
    Settings s;
    s.mouse_autoswap = 9;
    s.mod_panning    = 250;
    s.mouse_speed    = 0;
    settings_clamp(s);
    CHECK_EQ(s.mouse_autoswap, 1);
    CHECK_EQ(s.mod_panning, kModPanningMax);
    CHECK_EQ(s.mouse_speed, kMouseSpeedMin);
}

// Умолчания - это набор для TS-Config: машина со своей памятью, своим
// диском, своей клавиатурой и мышью получает от платы только звук.
// Набор меняет только устройства: подстройка остаётся. MUSICA ONLY - то же,
// что умолчание.
void test_presets() {
    Settings s;
    s.disksys      = static_cast<uint8_t>(DiskSys::TrDos);
    s.zcontroller  = static_cast<uint8_t>(Media::Sd);
    s.usb_mouse    = 1;
    s.ay_emulation = 1;
    s.wifi         = 1;
    s.psram_clock  = 0;
    s.mod_panning  = 40;
    settings_preset(s, Preset::MusicaOnly);
    const Settings d;
    CHECK_EQ(s.disksys, d.disksys);
    CHECK_EQ(s.zcontroller, d.zcontroller);
    CHECK_EQ(s.usb_mouse, d.usb_mouse);
    CHECK_EQ(s.ay_emulation, d.ay_emulation);
    CHECK_EQ(s.wifi, d.wifi);
    CHECK_EQ(s.gs, 0);
    CHECK_EQ(s.psram_clock, 0);
    CHECK_EQ(s.mod_panning, 40);

    settings_preset(s, Preset::DivMmc);
    CHECK(divmmc_selected(s));
    CHECK_EQ(s.divmmc_card1, static_cast<uint8_t>(Media::Sd));
    CHECK_EQ(s.zcontroller, static_cast<uint8_t>(Media::None));
    CHECK_EQ(s.reset_signal, 1);
    CHECK(keyboard_enabled(s));
    CHECK_EQ(s.usb_gamepad, 1);

    settings_preset(s, Preset::TrDos);
    CHECK_EQ(s.disksys, static_cast<uint8_t>(DiskSys::TrDos));
    CHECK_EQ(s.divmmc_card1, static_cast<uint8_t>(Media::None));
    CHECK_EQ(s.usb_mouse, 1);
}

void test_defaults_are_tsconfig() {
    const Settings s;
    CHECK_EQ(s.disksys, static_cast<uint8_t>(DiskSys::None));
    CHECK_EQ(s.zcontroller, static_cast<uint8_t>(Media::None));
    CHECK_EQ(s.divmmc_card1, static_cast<uint8_t>(Media::None));
    CHECK_EQ(s.divmmc_card2, static_cast<uint8_t>(Media::None));
    CHECK_EQ(s.usb_mouse, 0);
    CHECK_EQ(s.usb_gamepad, 0);
    CHECK_EQ(s.reset_signal, 0);
    CHECK(keyboard_enabled(s)); // клавиатура USB по умолчанию включена (2026-12-16)
    CHECK_EQ(s.gs, 0);
    CHECK_EQ(s.log, 1);
    CHECK_EQ(s.wifi, 0);
    // Умолчание - требование: панорама MOD разведена до упора, как на Amiga.
    CHECK_EQ(s.mod_panning, kModPanningMax);
    // Обмен кнопок мыши жестом выключен: обе кнопки разом нажимают и в
    // играх.
    CHECK_EQ(s.mouse_autoswap, 0);
}

// Блок, записанный прошивкой с меньшим числом полей, обязан остаться
// годным: иначе каждое дописанное поле стирает настройки у всех.
void test_store_reads_shorter_payload() {
    // Три последних поля плюс три байта добивки: хвост, которого в
    // старом блоке нет.
    const uint16_t kOldBytes = static_cast<uint16_t>(kLegacyBytes - 6u);
    Settings old             = other_than_default();
    old.log                  = 0; // хвост старого блока: этих байт в нём нет
    old.wifi                 = 1;
    old.mod_panning          = 50;

    uint8_t page[kStoreBlockBytes];
    block_build(page, old, 7u);
    // Укоротить payload и пересчитать сумму - ровно то, что записала бы
    // прошивка, у которой этих полей ещё не было.
    StoreHeader h{};
    std::memcpy(&h, page, sizeof(h));
    h.bytes      = kOldBytes;
    uint32_t crc = util::kCrc32Init;
    crc          = util::crc32_update(crc, reinterpret_cast<const uint8_t*>(&h.format), sizeof(h.format));
    crc          = util::crc32_update(crc, reinterpret_cast<const uint8_t*>(&h.bytes), sizeof(h.bytes));
    crc          = util::crc32_update(crc, reinterpret_cast<const uint8_t*>(&h.counter), sizeof(h.counter));
    h.crc        = util::crc32_update(crc, page + kPayloadOffset, h.bytes);
    std::memcpy(page, &h, sizeof(h));

    Settings got;
    CHECK(block_read(page, got));
    // Что в блоке было - прочитано; чего не было - умолчание, а не мусор.
    const Settings def;
    CHECK_EQ(got.disksys, old.disksys);
    CHECK_EQ(got.mouse_speed, old.mouse_speed);
    CHECK_EQ(got.log, def.log);
    CHECK_EQ(got.wifi, def.wifi);
    CHECK_EQ(got.mod_panning, def.mod_panning);
}

// Кто из настроек пользуется USB. Подъёмом стека это больше не
// управляет - он безусловный, - но в журнале по этому признаку видно,
// зачем хост поднят.
void test_usb_host_used_by_every_consumer() {
    Settings off;
    off.keyboard_layout = static_cast<uint8_t>(Layout::None);
    off.usb_mouse       = 0;
    off.usb_gamepad     = 0;
    CHECK(!usb_host_used(off));

    Settings kb        = off;
    kb.keyboard_layout = static_cast<uint8_t>(Layout::Picard);
    CHECK(usb_host_used(kb));

    Settings ms  = off;
    ms.usb_mouse = 1;
    CHECK(usb_host_used(ms));

    Settings gp    = off;
    gp.usb_gamepad = 1;
    CHECK(usb_host_used(gp));

    // Флешка нужна, только если её выбрало устройство карты.
    for (uint8_t Settings::*dev : {&Settings::divmmc_card1, &Settings::divmmc_card2, &Settings::zcontroller}) {
        Settings d = off;
        d.*dev     = static_cast<uint8_t>(Media::Sd);
        CHECK(!usb_host_used(d));
        d.*dev = static_cast<uint8_t>(Media::Usb);
        CHECK(usb_host_used(d));
    }
    // DIVMMC без карт включает первую на карте.
    Settings ds = off;
    ds.disksys  = static_cast<uint8_t>(DiskSys::DivMmc);
    settings_clamp(ds);
    CHECK_EQ(ds.divmmc_card1, static_cast<uint8_t>(Media::Sd));
    // Вторая включена - первую DIVMMC не трогает.
    Settings d2     = off;
    d2.disksys      = static_cast<uint8_t>(DiskSys::DivMmc);
    d2.divmmc_card2 = static_cast<uint8_t>(Media::Usb);
    settings_clamp(d2);
    CHECK_EQ(d2.divmmc_card1, static_cast<uint8_t>(Media::None));
    // Без DIVMMC карты могут быть выключены обе.
    Settings none = off;
    none.disksys  = static_cast<uint8_t>(DiskSys::TrDos);
    settings_clamp(none);
    CHECK_EQ(none.divmmc_card1, static_cast<uint8_t>(Media::None));

    // Умолчания: раскладка PICARD - USB поднимается ради клавиатуры; без неё
    // (мышь, джойстик и устройства карты выключены) USB не нужен никому.
    CHECK(usb_host_used(Settings{}));
    Settings no_keyboard;
    no_keyboard.keyboard_layout = static_cast<uint8_t>(Layout::None);
    CHECK(!usb_host_used(no_keyboard));
}

// --- Поля конфигуратора ---

// Номер поля по указателю на член: тест обязан знать, какой бит маски чей.
uint32_t field_index(uint8_t Settings::*f) {
    Settings mark;
    mark.*f = 0x5a;
    for (uint32_t i = 0; i < kPageFieldCount; ++i) {
        if (config_field_value(mark, i) == 0x5a && config_field_value(Settings{}, i) != 0x5a) return i;
    }
    CHECK(false);
    return 0;
}

// Все поля по номеру переносят настройки целиком: иначе правка в меню
// теряла бы поля.
void test_fields_round_trip() {
    const Settings want = other_than_default();
    Settings got;
    for (uint32_t i = 0; i < kPageFieldCount; ++i) {
        char* t = config_field_text(got, i);
        if (t != nullptr) {
            std::strcpy(t, config_field_text(want, i));
        } else {
            config_field_set(got, i, config_field_value(want, i));
        }
    }
    CHECK_EQ(std::memcmp(&got, &want, sizeof(Settings)), 0);
    std::printf("  configurator fields %u\n", static_cast<unsigned>(kPageFieldCount));
}

// Неактивные пункты: зависят от других полей, и правила считает плата.
void test_page_mask_follows_dependencies() {
    const uint32_t i_reset = field_index(&Settings::reset_signal);
    const uint32_t i_speed = field_index(&Settings::mouse_speed);

    Settings off;
    off.disksys   = static_cast<uint8_t>(DiskSys::None);
    off.usb_mouse = 0;
    settings_clamp(off);
    const uint64_t m_off = settings_active_mask(off);
    CHECK((m_off & (uint64_t{1} << i_speed)) == 0);
    // Сброс при выключенном DivMMC - на выбор пользователя.
    CHECK((m_off & (uint64_t{1} << i_reset)) != 0);

    Settings on;
    on.disksys      = static_cast<uint8_t>(DiskSys::DivMmc);
    on.usb_mouse    = 1;
    on.reset_signal = 0;
    settings_clamp(on);
    // DivMMC грузит машину со своей карты и обязан её сбросить.
    CHECK_EQ(on.reset_signal, 1);
    const uint64_t m_on = settings_active_mask(on);
    CHECK((m_on & (uint64_t{1} << i_speed)) != 0);
    CHECK((m_on & (uint64_t{1} << i_reset)) == 0);

    // Строки - только Wi-Fi: при WIFI=0 их не правят.
    for (uint32_t k = 0; k < kTextKeyCount; ++k) {
        const uint64_t bit = uint64_t{1} << (kTextFieldFirst + k);
        CHECK((m_off & bit) == 0);
        CHECK((m_on & bit) == 0);
    }
}

constexpr uint32_t kExtAt = kPayloadOffset + kLegacyBytes;

// Расширение с нужными записями поверх собранного блока: заголовок с
// суммой и записи следом.
void put_records(uint8_t* page, const uint8_t* records, uint16_t bytes) {
    std::memcpy(page + kExtAt + sizeof(ExtHeader), records, bytes);
    ExtHeader e{};
    e.magic = kExtMagic;
    e.bytes = bytes;
    e.crc   = util::crc32_update(util::kCrc32Init, page + kExtAt + sizeof(ExtHeader), bytes);
    std::memcpy(page + kExtAt, &e, sizeof(e));
}

// Блок прошивки без записей: неподвижная часть читается, поля записей
// остаются умолчаниями.
void test_store_block_without_records() {
    const Settings src = other_than_default();
    uint8_t page[kStoreBlockBytes];
    block_build(page, src, 3u);
    std::memset(page + kExtAt, 0xff, kStoreBlockBytes - kExtAt);

    Settings got;
    CHECK(block_read(page, got));
    const Settings def;
    CHECK(std::memcmp(&got, &src, kLegacyBytes) == 0);
    CHECK_EQ(got.joy_8bit, def.joy_8bit);
    CHECK(std::memcmp(got.joy_keys, def.joy_keys, sizeof(def.joy_keys)) == 0);
}

// Незнакомая запись пропускается, короткая ложится началом поверх
// умолчаний.
void test_store_records_unknown_and_short() {
    uint8_t page[kStoreBlockBytes];
    block_build(page, Settings{}, 3u);
    const uint8_t records[] = {
        99, 0, 3, 0, 0xaa, 0xbb, 0xcc, // номер 99, три байта
        2,  0, 2, 0, 0x07, 0x09,       // клавиши джойстика: только первая строка
        1,  0, 1, 0, 1,                // JOY_8BIT
    };
    put_records(page, records, sizeof(records));

    Settings got;
    CHECK(block_read(page, got));
    const Settings def;
    CHECK_EQ(got.joy_keys[0][0], 0x07);
    CHECK_EQ(got.joy_keys[0][1], 0x09);
    CHECK(std::memcmp(got.joy_keys[1], def.joy_keys[1], sizeof(def.joy_keys) - sizeof(def.joy_keys[0])) == 0);
    CHECK_EQ(got.joy_8bit, 1);
}

// Пульты - запись 23 мимо Settings: есть только там, где её передали, и
// переносятся из блока в блок байт в байт.
void test_store_pads() {
    uint8_t p0[kStoreBlockBytes], p1[kStoreBlockBytes];
    erase(p0);
    erase(p1);
    CHECK(store_pads(p0, p1) == nullptr);
    block_build(p0, Settings{}, 1u, nullptr);
    CHECK(block_pads(p0) == nullptr);
    static uint8_t pads[kPadStoreBytes];
    for (uint32_t i = 0; i < kPadStoreBytes; ++i) {
        pads[i] = static_cast<uint8_t>(i * 7u);
    }
    block_build(p1, other_than_default(), 2u, pads);
    const uint8_t* got = store_pads(p0, p1);
    CHECK(got != nullptr);
    CHECK(std::memcmp(got, pads, kPadStoreBytes) == 0);
    // Остальные записи на месте.
    Settings s;
    CHECK(block_read(p1, s));
    CHECK(same(s, other_than_default()));
    // Следующая запись берёт пульты из нынешнего блока.
    block_build(p0, Settings{}, 3u, store_pads(p0, p1));
    CHECK(std::memcmp(block_pads(p0), pads, kPadStoreBytes) == 0);
    // Сопряжённые Bluetooth - запись 26: рядом с пультами и без них.
    static uint8_t bt[kBtStoreBytes];
    for (uint32_t i = 0; i < kBtStoreBytes; ++i) {
        bt[i] = static_cast<uint8_t>(i * 11u);
    }
    CHECK(store_bt(p0, p1) == nullptr);
    block_build(p1, other_than_default(), 4u, pads, kPadStoreBytes, bt);
    CHECK(store_bt(p0, p1) != nullptr && std::memcmp(store_bt(p0, p1), bt, kBtStoreBytes) == 0);
    CHECK(std::memcmp(store_pads(p0, p1), pads, kPadStoreBytes) == 0);
    CHECK(block_read(p1, s));
    CHECK(same(s, other_than_default()));
    block_build(p1, Settings{}, 4u, nullptr, 0, bt);
    CHECK(block_pads(p1) == nullptr && std::memcmp(block_bt(p1), bt, kBtStoreBytes) == 0);
    // Запись без верхнего ряда клавиатур: хвост - нули.
    block_build(p1, Settings{}, 4u, nullptr, 0, bt, kBtBondsBytes);
    CHECK(std::memcmp(block_bt(p1), bt, kBtBondsBytes) == 0);
    CHECK_EQ(block_bt(p1)[kBtBondsBytes], 0u);
    CHECK_EQ(block_bt(p1)[kBtStoreBytes - 1u], 0u);
    // Запись прежней прошивки без системных кнопок: при записи блока хвост
    // добивается нулями.
    block_build(p1, Settings{}, 4u, pads, kPadEntriesBytes);
    uint32_t bytes = 0;
    got            = block_pads(p1, &bytes);
    CHECK_EQ(bytes, kPadStoreBytes);
    CHECK(std::memcmp(got, pads, kPadEntriesBytes) == 0);
    for (uint32_t i = kPadEntriesBytes; i < kPadStoreBytes; ++i) {
        CHECK_EQ(got[i], 0);
    }
}

void test_store_records_bad_crc_keeps_fixed_part() {
    const Settings src = other_than_default();
    uint8_t page[kStoreBlockBytes];
    block_build(page, src, 3u);
    page[kExtAt + sizeof(ExtHeader) + 4u] ^= 0x5au;

    Settings got;
    CHECK(block_read(page, got));
    CHECK(std::memcmp(&got, &src, kLegacyBytes) == 0);
    CHECK_EQ(got.joy_8bit, Settings{}.joy_8bit);
}

// Блок прежней прошивки: устройств карты в записях нет, выбор выводится из
// неподвижной части - носитель DivMMC при DISKSYS=DIVMMC, флаг и носитель
// Z-Controller. Вторая карта выключена.
void test_store_legacy_devices() {
    uint8_t page[kStoreBlockBytes];
    Settings old;
    old.disksys                  = static_cast<uint8_t>(DiskSys::DivMmc);
    old.legacy_divmmc_media      = static_cast<uint8_t>(Media::Usb);
    old.legacy_zcontroller       = 1;
    old.legacy_zcontroller_media = static_cast<uint8_t>(Media::Usb);
    block_build(page, old, 3u);
    std::memset(page + kExtAt, 0xff, kStoreBlockBytes - kExtAt);
    Settings got;
    CHECK(block_read(page, got));
    CHECK_EQ(got.divmmc_card1, static_cast<uint8_t>(Media::Usb));
    CHECK_EQ(got.divmmc_card2, static_cast<uint8_t>(Media::None));
    CHECK_EQ(got.zcontroller, static_cast<uint8_t>(Media::Usb));

    // Без DIVMMC носитель DivMMC прежде не значил ничего: карта выключена.
    old.disksys            = static_cast<uint8_t>(DiskSys::TrDos);
    old.legacy_zcontroller = 0;
    block_build(page, old, 4u);
    std::memset(page + kExtAt, 0xff, kStoreBlockBytes - kExtAt);
    CHECK(block_read(page, got));
    CHECK_EQ(got.divmmc_card1, static_cast<uint8_t>(Media::None));
    CHECK_EQ(got.zcontroller, static_cast<uint8_t>(Media::None));

    // Записи есть - они и действуют, старые байты не трогают.
    Settings now;
    now.legacy_zcontroller = 1;
    now.zcontroller        = static_cast<uint8_t>(Media::None);
    block_build(page, now, 5u);
    CHECK(block_read(page, got));
    CHECK_EQ(got.zcontroller, static_cast<uint8_t>(Media::None));
}

void test_ini_joy_keys() {
    const char text[] = "JOY_UP = w, kp_8\n"
                        "JOY_FIRE=ESC\n"
                        "JOY_FIRE2=A,B,C\n"
                        "JOY_LEFT=NONE\n"
                        "JOY_FIRE3=F1\n";
    Settings s;
    const IniResult r = ini_parse(text, sizeof(text) - 1u, s);
    CHECK_EQ(r.applied, 3u);
    CHECK_EQ(r.bad, 2u);
    CHECK_EQ(s.joy_keys[3][0], 0x1a);
    CHECK_EQ(s.joy_keys[3][1], 0x60);
    CHECK_EQ(s.joy_keys[1][0], 0);
    CHECK_EQ(s.joy_keys[1][1], 0);
    CHECK_EQ(s.joy_keys[6][0], 0x3a);
    // Esc и три клавиши на действие - отказ, строка прежняя.
    const Settings def;
    CHECK_EQ(s.joy_keys[4][0], def.joy_keys[4][0]);
    CHECK_EQ(s.joy_keys[5][0], def.joy_keys[5][0]);
}

// Esc и забой заняты отменой: числом из блока или со страницы они не проходят.
void test_clamp_joy_keys() {
    Settings s;
    s.joy_keys[0][0] = kKeyEsc;
    s.joy_keys[0][1] = 0x02;
    s.joy_keys[1][0] = 0xe0;
    s.joy_keys[2][1] = 0x63;
    s.joy_keys[3][1] = kKeyBackspace;
    settings_clamp(s);
    CHECK_EQ(s.joy_keys[3][1], 0);
    CHECK_EQ(s.joy_keys[0][0], 0);
    CHECK_EQ(s.joy_keys[0][1], 0);
    CHECK_EQ(s.joy_keys[1][0], 0);
    CHECK_EQ(s.joy_keys[2][1], 0x63);
}

// Привязки: поля вида клавиша за ключами таблицы, по клавише действия на
// поле. Кнопки 2..4 правятся только при восьмиразрядном Kempston, все
// привязки - только при включённой клавиатуре.
void test_joy_key_fields() {
    Settings s;
    s.keyboard_layout = static_cast<uint8_t>(Layout::Picard);
    s.joy_keys[3][1]  = 0x1a; // W вторым к вверх
    CHECK_EQ(kPageFieldCount, 51u);
    const uint32_t first   = kKeyCount;
    const PageFieldInfo fi = config_field_info(first + 7u);
    CHECK(fi.page_kind == PageKind::Key);
    CHECK_EQ(std::strcmp(fi.name, "JOY_UP 2"), 0);
    CHECK_EQ(config_field_value(s, first + 7u), 0x1a);

    // Правка: Q на второй огонь, Esc на огонь - Esc отсекается.
    Settings got = s;
    config_field_set(got, first + 10u, 0x14);
    config_field_set(got, first + 8u, kKeyEsc);
    settings_clamp(got);
    CHECK_EQ(got.joy_keys[5][0], 0x14);
    CHECK_EQ(got.joy_keys[4][0], 0);

    const uint64_t narrow = settings_active_mask(s);
    CHECK((narrow & (uint64_t{1} << (first + 8u))) != 0);  // огонь
    CHECK((narrow & (uint64_t{1} << (first + 10u))) == 0); // второй огонь
    s.joy_8bit = 1;
    CHECK((settings_active_mask(s) & (uint64_t{1} << (first + 10u))) != 0);
    s.keyboard_layout = static_cast<uint8_t>(Layout::None);
    CHECK((settings_active_mask(s) & (uint64_t{1} << first)) == 0);
}

} // namespace

// Сеть Wi-Fi: строки в файле, в странице конфигуратора и во флеше.
void test_wifi_texts() {
    Settings s;
    s.wifi = 1;
    // Файл: всё после "=" без пробелов по краям, регистр и пробелы внутри
    // сохраняются; длиннее предела - отказ.
    const char* ini = "WIFI_SSID = My Home Net \nwifi_password=p@ss W0rd;#\nWIFI_SSID_X=1\n";
    IniResult r     = ini_parse(ini, static_cast<uint32_t>(std::strlen(ini)), s);
    CHECK_EQ(r.applied, 2u);
    CHECK_EQ(std::string(s.wifi_ssid), std::string("My Home Net"));
    CHECK_EQ(std::string(s.wifi_pass), std::string("p@ss W0rd;#"));
    const std::string long_ssid = "WIFI_SSID=" + std::string(33, 'x') + "\n";
    r                           = ini_parse(long_ssid.c_str(), static_cast<uint32_t>(long_ssid.size()), s);
    CHECK_EQ(r.bad, 1u);
    CHECK_EQ(std::string(s.wifi_ssid), std::string("My Home Net"));

    // Выгрузка: имя сети пишется, пароль - нет.
    static char out[16384];
    ini_render(s, out, sizeof(out));
    const std::string text(out);
    CHECK(text.find("\nWIFI_SSID=My Home Net\n") != std::string::npos);
    CHECK(text.find("p@ss") == std::string::npos);
    CHECK(text.find("; WIFI_PASSWORD= (set, not written)") != std::string::npos);

    // Флеш: строки переживают запись и чтение.
    static uint8_t block[kStoreBlockBytes];
    block_build(block, s, 1);
    Settings back;
    CHECK(block_read(block, back));
    CHECK_EQ(std::string(back.wifi_pass), std::string("p@ss W0rd;#"));

    // Поля: текст, пароль - секрет; значение - длина; без Wi-Fi поля
    // недоступны.
    const uint32_t first     = kTextFieldFirst;
    const PageFieldInfo ssid = config_field_info(first);
    const PageFieldInfo pass = config_field_info(first + 1u);
    CHECK(ssid.page_kind == PageKind::Text);
    CHECK_EQ(ssid.max, 32u);
    CHECK(!ssid.secret);
    CHECK(pass.secret);
    CHECK_EQ(std::string(config_field_text(s, first)), std::string("My Home Net"));
    CHECK_EQ(config_field_value(s, first), 11u);
    CHECK((settings_active_mask(s) & (uint64_t{1} << first)) != 0);
    Settings off = s;
    off.wifi     = 0;
    CHECK((settings_active_mask(off) & (uint64_t{1} << first)) == 0);
    Settings got = s;
    std::strcpy(config_field_text(got, first), "Cafe");
    CHECK_EQ(config_field_value(got, first), 4u);
    CHECK_EQ(std::string(got.wifi_pass), std::string("p@ss W0rd;#"));
}

// Своё ПЗУ: имя в файле, незнакомая область - ПЗУ машины, при DivMMC поле
// неактивно и область не выбрана.
void test_custom_rom() {
    Settings s;
    const std::string text = "DISKSYS=TRDOS\nROM=SLOT2\n";
    const IniResult r      = ini_parse(text.c_str(), static_cast<uint32_t>(text.size()), s);
    CHECK_EQ(r.applied, 2u);
    CHECK_EQ(s.rom, static_cast<uint8_t>(RomSource::Slot2));
    CHECK_EQ(custom_rom_slot(s), 2u);
    const uint32_t i_rom = field_index(&Settings::rom);
    CHECK((settings_active_mask(s) & (uint64_t{1} << i_rom)) != 0);

    s.disksys = static_cast<uint8_t>(DiskSys::DivMmc);
    CHECK_EQ(custom_rom_slot(s), 0u);
    CHECK((settings_active_mask(s) & (uint64_t{1} << i_rom)) == 0);

    s.rom = 9;
    settings_clamp(s);
    CHECK_EQ(s.rom, static_cast<uint8_t>(RomSource::Board));

    // TR-DOS (Beta Disk платы): своё ПЗУ разрешено; последнее значение
    // переживает приведение, следующее за ним - уже ни одной системы. BDI -
    // не режим, а часть TRDOS.
    Settings b;
    const std::string bt = "DISKSYS=TRDOS\nROM=SLOT1\nDISKSYS=BDI\n";
    CHECK_EQ(ini_parse(bt.c_str(), static_cast<uint32_t>(bt.size()), b).applied, 2u);
    CHECK_EQ(b.disksys, static_cast<uint8_t>(DiskSys::TrDos));
    CHECK_EQ(custom_rom_slot(b), 1u);
    CHECK(!usb_medium_needed(b));
    settings_clamp(b);
    CHECK_EQ(b.disksys, static_cast<uint8_t>(DiskSys::TrDos));
    b.disksys = static_cast<uint8_t>(DiskSys::TrDosExt) + 1u;
    settings_clamp(b);
    CHECK_EQ(b.disksys, static_cast<uint8_t>(DiskSys::None));
    // Каждое имя таблицы разбирается в своё значение.
    for (const Named& n : kDiskSysNames) {
        Settings v;
        const std::string line = std::string("DISKSYS=") + n.name + "\n";
        CHECK_EQ(ini_parse(line.c_str(), static_cast<uint32_t>(line.size()), v).applied, 1u);
        CHECK_EQ(v.disksys, n.value);
    }
}

// Строк подсказки при переносе по словам, как в ConfigUi::render.
uint32_t help_lines(const char* h) {
    uint32_t lines = 0;
    for (;;) {
        while (*h == ' ') {
            ++h;
        }
        if (*h == 0) return lines;
        h += wrap_len(h, setup::ui::kInner);
        if (*h == '\n') ++h;
        ++lines;
    }
}

// Меню конфигуратора: каждое поле показано ровно одним пунктом, надписи и
// подсказки влезают в экран, переходы ведут на существующие экраны.
void test_menu_tree() {
    uint8_t shown[64]         = {};
    uint8_t tools[kToolCount] = {};
    for (uint32_t m = 0; m < kMenuCount; ++m) {
        const MenuDesc& d = kMenus[m];
        // Не влезший в экран список прокручивается; главный экран - без прокрутки.
        if (m == kMenuMain) CHECK(d.count + kMenuMainTop <= kMenuRowsMax);
        // Подменю начинается пунктом назад.
        if (m != kMenuMain) CHECK(d.items[0].type == MenuItemType::Back);
        CHECK(d.title != nullptr);
        for (uint32_t n = 0; n < d.count; ++n) {
            const MenuItemDesc& it = d.items[n];
            const uint8_t field    = it.key == nullptr ? kNoField : config_field_by_name(it.key);
            if (it.key != nullptr) CHECK(field != kNoField);
            if (it.type != MenuItemType::Blank && it.type != MenuItemType::Header) {
                CHECK(it.label != nullptr && std::strlen(it.label) <= kMenuLabelMax);
                CHECK(it.help != nullptr && std::strlen(it.help) <= kMenuHelpMax);
                CHECK(help_lines(it.help) <= 3u);
            }
            if (it.type == MenuItemType::Submenu) CHECK(it.menu < kMenuCount && it.menu != m);
            if (it.type == MenuItemType::Tool) {
                CHECK(it.menu != 0 && it.menu < kToolCount);
                CHECK_EQ(field, kNoField);
                if (it.menu < kToolCount) ++tools[it.menu];
            }
            if (it.type == MenuItemType::Field && field < kPageFieldCount) ++shown[field];
            if (it.type == MenuItemType::KeyRow && field + 1u < kPageFieldCount) {
                ++shown[field];
                ++shown[field + 1u];
            }
        }
    }
    for (uint32_t i = 0; i < kPageFieldCount; ++i) {
        CHECK_EQ(shown[i], 1u);
    }
    // Каждый инструмент - ровно одним пунктом.
    for (uint32_t t = 1; t < kToolCount; ++t) {
        CHECK_EQ(tools[t], 1u);
    }
}

// Образ ПЗУ: выбран в зону, записан загрузкой только после подписи, годен
// по сумме; в списке выбора ПЗУ область 2 названа своим файлом, 1 - номером.
void test_rom_areas() {
    static std::vector<uint8_t> stage(soundsinth::memory::kRomStageBytes);
    static uint8_t sector[platform::kRomSectorBytes];
    rom_stage_attach(stage.data());
    rom_stage_drop();
    uint8_t* const img = rom_stage_data(RomArea::Slot2);
    for (uint32_t i = 0; i < platform::kRomSlotBytes; ++i) {
        img[i] = static_cast<uint8_t>(i * 7u + 3u);
    }
    rom_stage_put(RomArea::Slot2, "QUORUM.ROM");
    CHECK(rom_stage_pending());
    CHECK_EQ(std::strcmp(rom_stage_name(RomArea::Slot2), "QUORUM.ROM"), 0);
    CHECK(rom_stage_name(RomArea::Slot1) == nullptr);
    // Без подписи загрузка не пишет.
    rom_stage_apply(sector);
    CHECK(rom_image(RomArea::Slot2) == nullptr);
    rom_stage_commit();
    rom_stage_apply(sector);
    CHECK(!rom_stage_pending());
    const uint8_t* const got = rom_image(RomArea::Slot2);
    CHECK(got != nullptr && std::memcmp(got, img, platform::kRomSlotBytes) == 0);
    CHECK_EQ(std::strcmp(rom_name(RomArea::Slot2), "QUORUM.ROM"), 0);
    CHECK_EQ(rom_name(RomArea::Slot1)[0], 0);
    Settings s;
    CHECK_EQ(std::strcmp(config_choice_name(Kind::Rom, 1, true), "SLOT1"), 0);
    CHECK_EQ(std::strcmp(config_choice_name(Kind::Rom, 2, true), "QUORUM.ROM"), 0);
    // Подпись снята: повторная загрузка ничего не пишет.
    rom_stage_apply(sector);
    // Образ испорчен - область негодна, имя остаётся.
    std::memset(sector, 0, sizeof(sector));
    CHECK(platform::rom_area_write(RomArea::Slot2, 0, sector));
    CHECK(rom_image(RomArea::Slot2) == nullptr);
    CHECK_EQ(std::strcmp(rom_name(RomArea::Slot2), "QUORUM.ROM"), 0);
}

// Экран инструмента: кольцо нажатий, строки добиты пробелами, счётчик
// обновлений растёт.
void test_tool_screen() {
    static uint8_t page[kConfigPageBytes];
    tool_area_reset(page);
    ToolScreen scr(page);
    ToolArea& a = scr.area();
    CHECK_EQ(a.cur_row, kToolNoCursor);
    CHECK_EQ(a.text[0][0], ' ');
    uint8_t k = 0;
    CHECK(!scr.key(k, ToolId::CardInfo));
    // ПЗУ кладёт два нажатия.
    a.tool    = static_cast<uint8_t>(ToolId::CardInfo);
    a.keys[0] = kToolKeyOpen;
    a.keys[1] = kToolKeyDown;
    a.req     = 2;
    CHECK(scr.tool() == ToolId::CardInfo);
    // Чужой потребитель нажатий открытого экрана не трогает.
    CHECK(!scr.key(k, ToolId::AtTerminal));
    CHECK_EQ(a.ack, 0u);
    CHECK(scr.key(k, ToolId::CardInfo));
    CHECK_EQ(k, kToolKeyOpen);
    CHECK(scr.key(k, ToolId::CardInfo));
    CHECK_EQ(k, kToolKeyDown);
    CHECK(!scr.key(k, ToolId::CardInfo));
    CHECK_EQ(a.ack, 2u);

    const uint8_t upd = a.upd;
    scr.putf(3, kToolYellow, "FREE %u", 12u);
    scr.publish();
    CHECK_EQ(a.upd, static_cast<uint8_t>(upd + 1u));
    CHECK(std::memcmp(a.text[3], " FREE 12 ", 9) == 0);
    CHECK_EQ(a.text[3][kToolCols - 1u], ' ');
    CHECK_EQ(a.attr[3], kToolYellow);
    // Непечатное заменяется, длинное обрезается по ширине.
    const char odd[] = {'A', 1, 'B', 0};
    scr.put(4, odd);
    CHECK(std::memcmp(a.text[4], " A?B", 4) == 0);
    scr.put(5, "0123456789012345678901234567890123456789");
    CHECK_EQ(a.text[5][kToolTextCols], '7');
    CHECK_EQ(a.text[5][kToolCols - 1u], ' ');
    CHECK_EQ(a.text[6][0], ' ');
    scr.progress(7, 50, 100);
    CHECK(std::memcmp(a.text[7], " [##########..........]  50%", 28) == 0);

    char size[16];
    tool_size_text(size, sizeof(size), 7948206080ull);
    CHECK_EQ(std::string(size), std::string("7.4 GB"));
    tool_size_text(size, sizeof(size), 32768u);
    CHECK_EQ(std::string(size), std::string("32 KB"));
    // Кластер FAT12 флешки - 512 Б, не "0 KB".
    tool_size_text(size, sizeof(size), 512u);
    CHECK_EQ(std::string(size), std::string("512 B"));
    tool_size_text(size, sizeof(size), 1023u);
    CHECK_EQ(std::string(size), std::string("1023 B"));
    tool_size_text(size, sizeof(size), 1024u);
    CHECK_EQ(std::string(size), std::string("1 KB"));
}

// Терминал AT: заглавные вне кавычек, готовые команды стрелками, перенос
// длинного ответа, отправленное - строкой своим цветом.
void test_at_terminal() {
    static uint8_t page[kConfigPageBytes];
    tool_area_reset(page);
    ToolScreen scr(page);
    AtTerminal t;
    t.reset();
    for (const char c : std::string("at+cwjap=\"Home\",\"pw\"")) {
        CHECK(!t.key(static_cast<uint8_t>(c)));
    }
    CHECK(t.key(kToolKeyEnter));
    CHECK_EQ(std::string(t.command()), std::string("AT+CWJAP=\"Home\",\"pw\""));
    CHECK(!t.key(kToolKeyEnter)); // пустая строка не уходит
    CHECK(!t.key(kToolKeyDown));
    CHECK(t.key(kToolKeyEnter));
    CHECK_EQ(std::string(t.command()), std::string("AT"));
    CHECK(!t.key(kToolKeyUp)); // первый пресет: на краю списка стоит
    CHECK(!t.key(kToolKeyDel));
    CHECK(t.key(kToolKeyEnter));
    CHECK_EQ(std::string(t.command()), std::string("A"));

    const char reply[] = "OK\r\n\r\n+CWLAP:(3,\"A very long network name here\",-67)\r\n";
    t.feed(reinterpret_cast<const uint8_t*>(reply), sizeof(reply) - 1u);
    t.render(scr);
    ToolArea& a    = scr.area();
    const auto row = [&](uint32_t i) { return std::string(a.text[i] + 1, kToolTextCols); };
    CHECK_EQ(row(AtTerminal::kOutLines - 1u).substr(0, 18), std::string("rk name here\",-67)"));
    CHECK_EQ(row(AtTerminal::kOutLines - 2u), std::string("+CWLAP:(3,\"A very long netwo"));
    CHECK_EQ(row(AtTerminal::kOutLines - 3u).substr(0, 3), std::string("OK "));
    CHECK_EQ(a.attr[AtTerminal::kOutLines - 4u], kToolCyan);
    CHECK_EQ(a.cur_row, AtTerminal::kInputLine);
    CHECK_EQ(a.cur_col, 3u);
}

// Раскладку страницы ПЗУ конфигуратора читает по ручной копии
// frontend/config_rom/page.inc: каждое имя оттуда сверяется с платой.
// Новое имя без строки здесь - тоже отказ.
// Экраны TOOLS на стороне Core1 без носителей: USB на ПК нет, флешки нет.
// Проверяется, когда экран публикуется и что с ним делают клавиши.
// Редактор профилей: меню с BACK, группы органов в две колонки (событие и
// с модификатором), окно события, системная кнопка и сочетания, второй
// пульт той же модели - своя запись.
void test_pad_editor() {
    using namespace devices::hid;
    using setup::tools::PadEditor;
    using setup::tools::PadLive;
    static uint8_t page[kConfigPageBytes];
    tool_area_reset(page);
    ToolScreen scr(page);
    const auto line = [&](uint32_t i) { return std::string(scr.area().text[i] + 1, kToolTextCols); };
    const auto box  = [&]() { return static_cast<int>(scr.area().box_rows); };
    // Строка, что начинается с s; -1 - нет. Профиль прокручивается, место
    // строки зависит от окна.
    const auto at = [&](const char* s) {
        for (uint32_t i = 0; i < kToolLines; ++i) {
            if (line(i).compare(0, std::strlen(s), s) == 0) return static_cast<int>(i);
        }
        return -1;
    };
    const auto attr_of = [&](const char* s) { return at(s) < 0 ? 0xff : static_cast<int>(scr.area().attr[at(s)]); };
    const auto sel     = [&]() { return static_cast<int>(scr.area().box_sel); };

    // DS3: кнопки CROSS CIRCLE SQUARE TRIANGLE и PS (11-я), шляпка, стик.
    // Строки профиля: 0 BACK, 1 пусто, 2 скорость, 3 шапка колонок, 4 D-PAD,
    // 5..8 шляпка, 9 L STICK, 10..13 стик, 14 BUTTONS, 15..18 кнопки,
    // 19 MENU, 20 PS.
    static PadStore store;
    store = PadStore{};
    PadLive pad{0x054c, 0x0268, 0x1234u, 0, 0, PadKind::Ds3};
    pad.present = 0xfu | (PadControls{1} << 10) | (PadControls{0xf} << kPadHatFirst) | (PadControls{0xf} << kPadAxisFirst);
    PadEditor ed;
    const auto watch2 = [&](PadControls c) {
        pad.pressed = c;
        ed.watch(&pad, 1);
        const bool r = ed.watch(&pad, 1);
        pad.pressed  = 0;
        ed.watch(&pad, 1);
        return r;
    };
    const auto key = [&](uint8_t k, int times = 1) {
        bool r = false;
        for (int i = 0; i < times; ++i) {
            r = ed.key(k, &pad, 1);
        }
        ed.render(scr, &pad, 1);
        return r;
    };
    static uint8_t file[devices::hid::kPadFileBytes];
    ed.open(&store, nullptr, 0, file);
    CHECK(ed.watch(&pad, 1));
    ed.render(scr, &pad, 1);
    // Меню: BACK первой строкой, через пустую вид и VID:PID, через пустую
    // системная, модификатор, сочетания, через пустую профили; файл и
    // пресет - в каждом профиле.
    CHECK_EQ(line(0).substr(0, 11), std::string(" BACK [ESC]"));
    CHECK_EQ(line(1), std::string(kToolTextCols, ' '));
    CHECK_EQ(line(2).substr(0, 14), std::string(" TYPE     DS3 "));
    CHECK_EQ(line(3).substr(0, 25), std::string(" VID:PID  054C:0268 1/1  "));
    CHECK_EQ(line(5).substr(0, 19), std::string(" SYSTEM BUTTON   PS")); // по умолчанию
    CHECK_EQ(line(6).substr(0, 18), std::string(" MODIFIER        -"));
    CHECK_EQ(line(7).substr(0, 23), std::string(" SYSTEM COMBOS   0 OF 7"));
    CHECK_EQ(line(9).substr(0, 10), std::string(" PROFILE 1"));
    CHECK_EQ(line(11).substr(0, 10), std::string(" PROFILE 3"));
    CHECK_EQ(line(12), std::string(kToolTextCols, ' '));
    CHECK_EQ(scr.area().attr[5], kToolBar);
    CHECK(!ed.holds_esc());

    // Профиль 1: BACK, скорость, файл и пресет, группы; умолчание -
    // направления и FIRE..FIRE4; PS - системная. Имя профиля - в заголовке
    // рамки. Курсор на скорости, ниже - LOAD, SAVE, PRESET, через пустую и
    // заголовок группы органы; выбранная ячейка - курсором на 10 клеток.
    key(kToolKeyDown, 3);
    key(kToolKeyEnter);
    CHECK(ed.holds_esc());
    CHECK_EQ(std::string(scr.area().title).substr(0, 14), std::string("PROFILE 1  DS3"));
    // 24 строки в 14: метки "---" сверху и снизу, пунктов 12.
    CHECK(line(0u).find("---") == std::string::npos);
    CHECK(line(13u).find("---") != std::string::npos);
    CHECK_EQ(at("BACK [ESC] "), 1);
    CHECK_EQ(attr_of("MOUSE SPEED     5 OF 8"), kToolBar);
    CHECK_EQ(at("LOAD FROM FILE"), 4);
    CHECK_EQ(at("SAVE TO FILE"), 5);
    CHECK_EQ(at("DEFAULT PRESET"), 6);
    CHECK_EQ(line(7), std::string(kToolTextCols, ' '));
    CHECK(at("D-PAD    EVENT") >= 0);
    CHECK_EQ(attr_of("D-PAD "), kToolCyan);
    CHECK(at("UP       K UP") >= 0);
    key(kToolKeyDown, 4);
    CHECK_EQ(attr_of("UP      [K UP"), kToolBar);
    CHECK_EQ(static_cast<int>(scr.area().cur_row), at("UP      [K UP"));
    CHECK_EQ(static_cast<int>(scr.area().cur_col), 9);
    CHECK_EQ(static_cast<int>(scr.area().cur_len), 10);
    key(kToolKeyRight); // без модификатора второй колонки нет
    CHECK_EQ(static_cast<int>(scr.area().cur_col), 9);

    // Кнопку 2 держат два опроса - курсор на ней (строка 16, список
    // сдвинут на пять). Enter - окно: заголовок и тело в строках
    // экрана, рамку рисует конфигуратор.
    CHECK(watch2(2));
    ed.render(scr, &pad, 1);
    CHECK_EQ(attr_of("CIRCLE  [K FIRE2 ]"), kToolBar);
    CHECK(line(0u).find("---") != std::string::npos); // выше есть ещё
    CHECK_EQ(box(), 0);
    key(kToolKeyEnter);
    // Высота постоянная: поля сверху, COMBO, APPLY и CANCEL внизу.
    CHECK_EQ(box(), 8);
    CHECK_EQ(static_cast<int>(scr.area().box_top), 1);
    CHECK_EQ(sel(), 0);
    CHECK_EQ(line(1).substr(0, 7), std::string("CIRCLE "));
    CHECK_EQ(line(2).substr(0, 23), std::string("TYPE      KEMPSTON JOY "));
    CHECK_EQ(line(3).substr(0, 15), std::string("EVENT     FIRE2"));
    CHECK_EQ(line(4).substr(0, 5), std::string("     "));
    CHECK_EQ(line(7).substr(0, 14), std::string("COMBO     FREE"));
    CHECK_EQ(line(8).substr(0, 6), std::string("APPLY "));
    CHECK_EQ(line(9).substr(0, 7), std::string("CANCEL "));
    CHECK_EQ(static_cast<int>(scr.area().cur_row), static_cast<int>(kToolNoCursor));

    // CURSOR UP: клавиши видны, но курсор их обходит.
    key(kToolKeyRight, 2);
    CHECK_EQ(box(), 8);
    CHECK_EQ(line(2).substr(0, 16), std::string("TYPE      CURSOR"));
    CHECK_EQ(line(4).substr(0, 12), std::string("KEY 1     CS"));
    CHECK_EQ(line(5).substr(0, 12), std::string("KEY 2     7 "));
    key(kToolKeyDown, 2);
    CHECK_EQ(sel(), 6); // APPLY
    CHECK(key(kToolKeyEnter));
    CHECK_EQ(box(), 0);
    CHECK_EQ(store.entry[0].vid[0], 0x4c);
    CHECK_EQ(store.entry[0].serial_crc[0], 0x34);
    CHECK_EQ(store.entry[0].profile[0].target[1][0], target_key(0, 0));
    CHECK_EQ(store.entry[0].profile[0].target[1][1], target_key(4, 3));
    CHECK_EQ(store.system[0].button, 11);
    PadOutput o = pad_apply(store.entry[0].profile[0], PadControls{2});
    CHECK_EQ(o.rows[0], 1);
    CHECK_EQ(o.rows[4], 8);
    CHECK_EQ(attr_of("CIRCLE  [CUR UP  ]"), kToolYellow);
    CHECK_EQ(std::string(scr.area().title).substr(14, 2), std::string(" *"));
    CHECK_EQ(line(kToolHintLine + 2).substr(0, 11), std::string("* NOT SAVED"));

    // CUSTOM берёт клавиши события и правит их; CANCEL ничего не меняет.
    key(kToolKeyEnter);
    key(kToolKeyLeft, 3);
    CHECK_EQ(line(2).substr(0, 16), std::string("TYPE      CUSTOM"));
    key(kToolKeyDown);
    CHECK(key('w') == false);
    key(kToolKeyDown);
    key(kToolKeyDel);
    CHECK_EQ(line(4).substr(0, 12), std::string("KEY 2     - "));
    CHECK_EQ(sel(), 2);
    key(kToolKeyEnter);
    key(kToolKeyDown);
    CHECK(!key(kToolKeyEnter));
    CHECK_EQ(box(), 0);
    CHECK_EQ(store.entry[0].profile[0].target[1][1], target_key(4, 3));
    key(kToolKeyEnter);
    key(kToolKeyLeft, 3);
    key(kToolKeyDown);
    key('w');
    key(kToolKeyDown);
    key(kToolKeyDel);
    key(kToolKeyEnter);
    CHECK(key(kToolKeyEnter));
    CHECK_EQ(store.entry[0].profile[0].target[1][0], target_key(2, 1));
    CHECK_EQ(store.entry[0].profile[0].target[1][1], kTargetNone);
    // Буква в списке - клавиша сразу.
    CHECK(key('q'));
    CHECK_EQ(store.entry[0].profile[0].target[1][0], target_key(2, 0));

    // MOUSE RIGHT на стик: скорость по отклонению. Строка скорости сверху:
    // ступень 6 - 300 точек в секунду.
    const uint8_t xr = pad_axis_control(Axis::X, true);
    CHECK(watch2(PadControls{1} << xr));
    key(kToolKeyEnter);
    key(kToolKeyRight);
    CHECK_EQ(line(2).substr(0, 24), std::string("TYPE      KEMPSTON MOUSE"));
    key(kToolKeyDown);
    key(kToolKeyRight, 3);
    key(kToolKeyEnter);
    CHECK(key(kToolKeyEnter));
    CHECK_EQ(store.entry[0].profile[0].target[xr][0], target_mouse(PadMouse::Right));
    uint8_t depth[2 * kPadAxes] = {};
    depth[xr - kPadAxisFirst]   = 128;
    CHECK_EQ(pad_apply(store.entry[0].profile[0], PadControls{1} << xr, depth).mouse_x, 100);
    CHECK_EQ(pad_apply(store.entry[0].profile[0], PadControls{1} << xr).mouse_x, 200);
    key(kToolKeyUp, 30); // до BACK, пустая под ним пропускается
    key(kToolKeyDown);
    CHECK(key(kToolKeyRight));
    CHECK(at("MOUSE SPEED     6 OF 8") >= 0);
    CHECK_EQ(pad_mouse_speed(store.entry[0].profile[0]), 300);
    key(kToolKeyRight, 5);
    CHECK(at("MOUSE SPEED     8 OF 8") >= 0);

    // ESC - в меню; модификатор - TRIANGLE нажатием.
    key(kToolKeyEsc);
    CHECK(!ed.holds_esc());
    key(kToolKeyUp, 2);
    key(kToolKeyEnter);
    CHECK(ed.holds_esc());
    CHECK(watch2(8));
    CHECK_EQ(store.modifier[0].button, 4);
    ed.render(scr, &pad, 1);
    CHECK_EQ(line(6).substr(0, 25), std::string(" MODIFIER        TRIANGLE"));

    // В профиле вторая колонка - с модификатором. Нажатый при модификаторе
    // орган ведёт курсор на свою строку, во вторую колонку.
    key(kToolKeyDown, 2);
    key(kToolKeyEnter);
    CHECK(at("D-PAD    EVENT     +TRIANGLE") >= 0);
    pad.pressed = 8 | 1;
    ed.watch(&pad, 1);
    CHECK(ed.watch(&pad, 1));
    pad.pressed = 0;
    ed.watch(&pad, 1);
    ed.render(scr, &pad, 1);
    CHECK(at("CROSS    K FIRE   [-       ]") >= 0);
    CHECK_EQ(static_cast<int>(scr.area().cur_col), 19);

    // Окно второй колонки: галка стоит. Сняли - сочетание CROSS занято
    // K FIRE: APPLY его заменяет, а из второй колонки событие уходит.
    key(kToolKeyEnter);
    CHECK_EQ(line(5).substr(0, 13), std::string("MODIFIER  [X]"));
    CHECK_EQ(line(7).substr(0, 14), std::string("COMBO     FREE"));
    key(kToolKeyDown);
    key('z');
    key(kToolKeyDown, 2);
    key(kToolKeyEnter);
    CHECK_EQ(line(5).substr(0, 13), std::string("MODIFIER  [ ]"));
    CHECK_EQ(line(7).substr(0, 22), std::string("COMBO     BUSY: K FIRE"));
    key(kToolKeyRight);
    CHECK_EQ(line(7).substr(0, 14), std::string("COMBO     FREE"));
    key(kToolKeyRight);
    key(kToolKeyDown);
    CHECK(key(kToolKeyEnter));
    CHECK_EQ(store.entry[0].profile[0].target[0][0], target_key(0, 1));
    CHECK_EQ(store.modifier[0].target[0][0][0], kTargetNone);
    CHECK(at("CROSS   [Z       ] -        ") >= 0);

    // Обратно в слой модификатора: CROSS пустеет, вторая колонка - Z.
    key(kToolKeyEnter);
    key(kToolKeyDown, 3);
    key(kToolKeyEnter);
    CHECK_EQ(line(7).substr(0, 14), std::string("COMBO     FREE"));
    key(kToolKeyDown);
    CHECK(key(kToolKeyEnter));
    CHECK_EQ(store.entry[0].profile[0].target[0][0], kTargetNone);
    CHECK_EQ(store.modifier[0].target[0][0][0], target_key(0, 1));
    CHECK(at("CROSS    -        [Z       ]") >= 0);
    o = pad_apply(store.entry[0].profile[0], 1, nullptr, store.modifier[0].target[0], 1);
    CHECK_EQ(o.rows[0], 2);
    CHECK_EQ(pad_apply(store.entry[0].profile[0], 1).rows[0], 0);
    key(kToolKeyLeft);
    CHECK_EQ(static_cast<int>(scr.area().cur_col), 9);

    // Системная - TRIANGLE: модификатор с неё снимается; шляпка не годится.
    key(kToolKeyEsc);
    key(kToolKeyUp, 3);
    key(kToolKeyEnter);
    watch2(PadControls{1} << kPadHatFirst);
    CHECK_EQ(store.system[0].button, 11);
    CHECK(watch2(8));
    CHECK_EQ(store.system[0].button, 4);
    CHECK_EQ(store.modifier[0].button, 0);
    CHECK(!ed.holds_esc());

    // Сочетания: BACK первой строкой; PROFILE 1 - CROSS; системная в
    // сочетание не идёт; NMI - CROSS забирает его у PROFILE 1.
    key(kToolKeyDown, 2);
    key(kToolKeyEnter);
    CHECK_EQ(line(0).substr(0, 11), std::string(" BACK [ESC]"));
    CHECK_EQ(line(2).substr(0, 27), std::string(" COMBOS: TRIANGLE + BUTTON "));
    CHECK_EQ(line(4).substr(0, 7), std::string(" ACTION"));
    CHECK_EQ(scr.area().attr[5], kToolBar);
    key(kToolKeyEnter);
    watch2(8);
    CHECK_EQ(store.system[0].combo[0], 0);
    CHECK(watch2(1));
    CHECK_EQ(store.system[0].combo[0], 1);
    key(kToolKeyDown, 3);
    key(kToolKeyEnter);
    CHECK(watch2(1));
    CHECK_EQ(store.system[0].combo[3], 1);
    CHECK_EQ(store.system[0].combo[0], 0);
    ed.render(scr, &pad, 1);
    CHECK_EQ(line(8).substr(0, 21), std::string(" NMI            CROSS"));
    key(kToolKeyUp, 4); // BACK
    key(kToolKeyEnter);
    CHECK(!ed.holds_esc());

    // Такой же пульт с другим номером видит запись модели, а правка
    // заводит ему свою с копией профилей, системной и слоя модификатора:
    // прежняя уходит второй.
    PadLive twin    = pad;
    twin.serial_crc = 0x9999u;
    CHECK(ed.watch(&twin, 1));
    ed.key(kToolKeyUp, &twin, 1);
    ed.key(kToolKeyUp, &twin, 1); // SYSTEM BUTTON
    CHECK(ed.key(kToolKeyDel, &twin, 1));
    CHECK_EQ(store.entry[0].serial_crc[0], 0x99);
    CHECK_EQ(store.entry[1].serial_crc[0], 0x34);
    CHECK_EQ(store.system[0].button, 0);
    CHECK_EQ(store.system[1].button, 4);
    CHECK_EQ(store.system[0].combo[3], 1);
    CHECK_EQ(store.entry[0].profile[0].target[1][0], target_key(2, 0));
    CHECK_EQ(store.modifier[0].target[0][0][0], target_key(0, 1));

    // BACK меню закрывает экран.
    CHECK(!ed.closed());
    ed.key(kToolKeyUp, &twin, 1);
    ed.key(kToolKeyEnter, &twin, 1);
    CHECK(ed.closed());

    // Без пультов - BACK и строка подсказки.
    ed.open(&store, nullptr, 0, file);
    ed.watch(nullptr, 0);
    ed.render(scr, nullptr, 0);
    CHECK_EQ(line(0).substr(0, 11), std::string(" BACK [ESC]"));
    CHECK_EQ(line(2).substr(0, 11), std::string(" NO GAMEPAD"));
    ed.key(kToolKeyEnter, nullptr, 0);
    CHECK(ed.closed());
}

// Набор пульта в файл .jmap и обратно; просьбы редактора о диалоге файла;
// пресет.
void test_pad_file() {
    using namespace devices::hid;
    PadOne o{};
    o.profile              = kDefaultPadProfile;
    o.profile.target[3][0] = target_key(2, 0);
    o.layer[5][1]          = target_joy(4);
    static uint8_t file[kPadFileBytes];
    pad_file_build(o, PadKind::Ds4, file);
    CHECK_EQ(kPadFileBytes, 157u);
    CHECK(std::memcmp(file, "JMAP", 4) == 0);
    CHECK_EQ(file[4], kPadFileVersion);
    CHECK_EQ(file[5], static_cast<uint8_t>(PadKind::Ds4));
    PadOne back{};
    CHECK(pad_file_read(file, kPadFileBytes, back));
    CHECK(std::memcmp(&back, &o, sizeof(o)) == 0);
    CHECK(!pad_file_check(file, kPadFileBytes - 1u));
    file[100] ^= 1u;
    CHECK(!pad_file_check(file, kPadFileBytes));
    file[100] ^= 1u;
    char name[kPadFileNameMax];
    pad_file_name(PadKind::Xbox, 0, name);
    CHECK_EQ(std::string(name), std::string("xbox-1.jmap"));
    pad_file_name(PadKind::DualSense, 1, name);
    CHECK_EQ(std::string(name), std::string("ps2-2.jmap"));
    pad_file_name(PadKind::Hid, 2, name);
    CHECK_EQ(std::string(name), std::string("hid-3.jmap"));
    CHECK(pad_preset(PadKind::Ds3) == nullptr);
    // Пресет Xbox - набор с платы, сумма сходится.
    CHECK(pad_preset(PadKind::Xbox) != nullptr);

    // Редактор: действия - строками вверху открытого профиля, под скоростью;
    // PROFILE 2.
    static PadStore store;
    store = PadStore{};
    PadLive pad{0x054c, 0x05c4, 0x77u, 0xfu, 0, PadKind::Ds4};
    PadEditor e;
    static uint8_t buf[kPadFileBytes];
    e.open(&store, nullptr, 0, buf);
    e.watch(&pad, 1);
    for (int i = 0; i < 4; ++i) {
        e.key(kToolKeyDown, &pad, 1);
    }
    e.key(kToolKeyEnter, &pad, 1);
    e.key(kToolKeyDown, &pad, 1); // LOAD FROM FILE
    e.key(kToolKeyDown, &pad, 1); // SAVE TO FILE

    // SAVE TO FILE: профиль в буфер, просьба Save с видом и номером профиля.
    uint8_t kind = 0xff;
    CHECK(e.file_request(kind) == ToolFile::None);
    e.key(kToolKeyEnter, &pad, 1);
    CHECK(e.file_request(kind) == ToolFile::Save);
    CHECK_EQ(kind, setup::ui::file_kind_of(static_cast<uint8_t>(PadKind::Ds4), 1));
    CHECK(e.file_request(kind) == ToolFile::None); // берётся один раз
    CHECK(pad_file_read(buf, kPadFileBytes, back));
    CHECK(std::memcmp(&back.profile, &kDefaultPadProfile, sizeof(PadProfile)) == 0);
    CHECK(!e.file_done(true, &pad, 1)); // записан - запись пультов не тронута
    CHECK(!e.dirty());

    // LOAD FROM FILE: профиль из файла ложится только в PROFILE 2.
    e.key(kToolKeyUp, &pad, 1);
    e.key(kToolKeyEnter, &pad, 1);
    CHECK(e.file_request(kind) == ToolFile::Load);
    std::memcpy(buf, file, kPadFileBytes);
    CHECK(e.file_done(true, &pad, 1));
    CHECK(e.dirty());
    CHECK_EQ(store.entry[0].pid[0], 0xc4);
    CHECK_EQ(store.entry[0].profile[1].target[3][0], target_key(2, 0));
    CHECK_EQ(store.modifier[0].target[1][5][1], target_joy(4));
    CHECK(std::memcmp(&store.entry[0].profile[0], &kDefaultPadProfile, sizeof(PadProfile)) == 0);
    CHECK_EQ(store.modifier[0].target[0][5][1], 0);
    // Отмена диалога ничего не меняет.
    e.key(kToolKeyEnter, &pad, 1);
    CHECK(e.file_request(kind) == ToolFile::Load);
    CHECK(!e.file_done(false, &pad, 1));
    CHECK_EQ(store.entry[0].profile[1].target[3][0], target_key(2, 0));

    // DEFAULT PRESET: без пресета вида PROFILE 2 - умолчание, слой пуст.
    e.key(kToolKeyDown, &pad, 1);
    e.key(kToolKeyDown, &pad, 1);
    CHECK(e.key(kToolKeyEnter, &pad, 1));
    CHECK(std::memcmp(&store.entry[0].profile[1], &kDefaultPadProfile, sizeof(PadProfile)) == 0);
    CHECK_EQ(store.modifier[0].target[1][5][1], 0);
}

void test_tools_serve() {
    using setup::tools::tools_serve;
    static uint8_t page[kConfigPageBytes];
    tool_area_reset(page);
    ToolScreen scr(page);
    ToolArea& a      = scr.area();
    const auto press = [&](uint8_t k) {
        a.keys[a.req % kToolKeySlots] = k;
        a.req                         = static_cast<uint8_t>(a.req + 1u);
    };
    const auto open = [&](ToolId t) {
        a.tool = static_cast<uint8_t>(t);
        press(kToolKeyOpen);
    };
    const auto line = [&](uint32_t i) { return std::string(a.text[i] + 1, kToolTextCols); };

    // Памяти нет: на открытие - строка отказа, экран готов.
    soundsinth::memory::Arena tiny;
    static uint8_t tiny_buf[64];
    tiny.base     = tiny_buf;
    tiny.capacity = sizeof(tiny_buf);
    tiny.floor    = sizeof(tiny_buf);
    soundsinth::memory::TrackScratch no_mem{&tiny};
    open(ToolId::BoardInfo);
    uint8_t upd = a.upd;
    tools_serve(page, no_mem);
    CHECK_EQ(a.upd, static_cast<uint8_t>(upd + 1u));
    CHECK(scr.state() == ToolState::Ready);
    CHECK_EQ(line(0).substr(0, 23), std::string("NO MEMORY FOR THE TOOLS"));
    CHECK_EQ(a.attr[0], kToolAlert);
    // Без нажатий - ничего.
    upd = a.upd;
    tools_serve(page, no_mem);
    CHECK_EQ(a.upd, upd);

    static uint8_t pool[16384];
    soundsinth::memory::Arena arena;
    arena.base     = pool;
    arena.capacity = sizeof(pool);
    arena.floor    = sizeof(pool);
    soundsinth::memory::TrackScratch scratch{&arena};
    const auto serve = [&]() {
        upd = a.upd;
        tools_serve(page, scratch);
        return static_cast<uint32_t>(static_cast<uint8_t>(a.upd - upd));
    };

    // Сведения о плате: кадр на открытие, затем раз в секунду.
    open(ToolId::BoardInfo);
    CHECK_EQ(serve(), 1u);
    CHECK(scr.state() == ToolState::Ready);
    g_test_time_us += 500000u;
    CHECK_EQ(serve(), 0u);
    g_test_time_us += 500000u;
    CHECK_EQ(serve(), 1u);
    CHECK_EQ(serve(), 0u);
    // Забой закрывает экран с этой стороны: Closed и кадр.
    press(kToolKeyDel);
    CHECK_EQ(serve(), 1u);
    CHECK(scr.state() == ToolState::Closed);
    g_test_time_us += 2000000u;
    CHECK_EQ(serve(), 0u);
    // Забой и Enter без открытого экрана не делают ничего.
    press(kToolKeyDel);
    press(kToolKeyEnter);
    CHECK_EQ(serve(), 0u);
    CHECK(scr.state() == ToolState::Closed);

    // Список USB: обновляется раз в секунду, закрытие от ПЗУ кадра не даёт.
    open(ToolId::UsbInfo);
    CHECK_EQ(serve(), 1u);
    CHECK(scr.state() == ToolState::Ready);
    g_test_time_us += 1000000u;
    CHECK_EQ(serve(), 1u);
    press(kToolKeyClose);
    CHECK_EQ(serve(), 0u);
    g_test_time_us += 1000000u;
    CHECK_EQ(serve(), 0u);

    // Проверка флешки без флешки: кадр отказа, дальше тишина; Enter и ESC
    // ничего не меняют, экран остаётся открытым.
    open(ToolId::UsbCheck);
    CHECK_EQ(serve(), 1u);
    CHECK(scr.state() == ToolState::Ready);
    CHECK_EQ(line(0).substr(0, 11), std::string("NO USB DISK"));
    g_test_time_us += 300000u;
    CHECK_EQ(serve(), 0u);
    press(kToolKeyEnter);
    press(kToolKeyEsc);
    CHECK_EQ(serve(), 0u);
    CHECK(scr.state() == ToolState::Ready);
    press(kToolKeyDel);
    CHECK_EQ(serve(), 1u);
    CHECK(scr.state() == ToolState::Closed);

    // USB HID без устройств: кадр на открытие, без новых отчётов - тишина.
    open(ToolId::UsbHid);
    CHECK_EQ(serve(), 1u);
    CHECK_EQ(line(0).substr(0, 18), std::string("NO USB HID DEVICES"));
    g_test_time_us += 150000u;
    CHECK_EQ(serve(), 0u);
    press(kToolKeyClose);
    CHECK_EQ(serve(), 0u);

    // Строка списка Bluetooth: адрес, длинное имя, имя не ASCII - по ширине экрана.
    platform::BtDevice bd{{0x4d, 0xab, 0x4f, 0xe5, 0x2a, 0xb9}, true, platform::BtKind::Keyboard, -100, ""};
    char text[64];
    bt_device_line(text, sizeof(text), bd);
    CHECK_EQ(std::string(text), std::string("KBD 4D:AB:4F:E5:2A:B9 LE-100"));
    // Окно устройства: сведения, пустая строка, пункты; окно кода.
    ToolScreen window(page);
    window.clear();
    bt_dialog(window, bd, false, false, 1);
    CHECK_EQ(line(0).substr(0, 20), std::string("CONNECT THIS DEVICE?"));
    CHECK_EQ(line(3).substr(0, 23), std::string("ADDR  4D:AB:4F:E5:2A:B9"));
    CHECK_EQ(line(7).substr(0, 12), std::string("YES, CONNECT"));
    CHECK_EQ(line(8).substr(0, 2), std::string("NO"));
    CHECK_EQ(window.area().box_rows, 8);
    CHECK_EQ(window.area().box_sel, 7);
    window.clear();
    bt_dialog(window, bd, true, true, 0);
    CHECK_EQ(line(7).substr(0, 10), std::string("DISCONNECT"));
    CHECK_EQ(line(8).substr(0, 12), std::string("SETUP F1-F12"));
    CHECK_EQ(window.area().box_rows, 10);
    window.clear();
    platform::BtFKeys fkeys{true, 3, platform::BtFKeyNote::None, {}};
    fkeys.key[0] = platform::BtFKey::Set;
    fkeys.key[1] = platform::BtFKey::Skipped;
    fkeys.key[2] = platform::BtFKey::Own;
    bt_fkeys_window(window, bd, fkeys);
    CHECK_EQ(line(4).substr(0, 16), std::string("PRESS THE KEY F4"));
    CHECK_EQ(line(7).substr(0, 23), std::string("F1  --  F3  ..  ..  .. "));
    fkeys.at = platform::kBtFKeys;
    for (platform::BtFKey& k : fkeys.key) {
        k = platform::BtFKey::Set;
    }
    window.clear();
    bt_fkeys_window(window, bd, fkeys);
    CHECK_EQ(line(4).substr(0, 24), std::string("DONE. SAVE THE SETTINGS,"));
    CHECK_EQ(line(8).substr(0, 23), std::string("F7  F8  F9  F10 F11 F12"));
    window.clear();
    bt_progress(window, bd, {platform::BtPhase::Passkey, 6, 1234, nullptr, true, false});
    CHECK_EQ(line(5).substr(0, 6), std::string("001234"));
    CHECK_EQ(window.area().box_sel, 3);
    window.clear();
    bt_progress(window, bd, {platform::BtPhase::Failed, 0, 0, "no answer", true, false});
    CHECK_EQ(line(4).substr(0, 9), std::string("NO ANSWER"));
    window.clear();

    CHECK(std::strlen(text) <= kToolTextCols);
    bd.le   = false;
    bd.kind = platform::BtKind::Gamepad;
    bd.rssi = 0;
    std::strcpy(bd.name, "Wireless Controller \xd0\x96");
    bt_device_line(text, sizeof(text), bd);
    CHECK_EQ(std::string(text), std::string("PAD Wireless Control  BT"));
    std::strcpy(bd.name, "\xd0\x96K");
    bt_device_line(text, sizeof(text), bd);
    CHECK_EQ(std::string(text), std::string("PAD ?K                BT"));

    // Bluetooth без адаптера: кадр на открытие, дальше тишина.
    open(ToolId::Bluetooth);
    CHECK_EQ(serve(), 1u);
    CHECK_EQ(line(0).substr(0, 20), std::string("NO BLUETOOTH ADAPTER"));
    CHECK_EQ(serve(), 0u);
    press(kToolKeyEnter);
    CHECK_EQ(serve(), 1u);
    press(kToolKeyDel);
    CHECK_EQ(serve(), 1u);
    CHECK(scr.state() == ToolState::Closed);

    // Экран терминала ведёт Core0: здесь он не обслуживается.
    open(ToolId::AtTerminal);
    CHECK_EQ(serve(), 0u);
    a.tool = static_cast<uint8_t>(ToolId::None);
    tool_area_reset(page);
}

void run_config_tests() {
    std::printf("test_config\n");
    test_wifi_texts();
    test_store_empty_flash();
    test_store_alternates_and_survives_torn_write();
    test_store_rejects_foreign_format();
    test_store_counter_wraps();
    test_ini_round_trip();
    test_ini_ignores_spaces_and_junk();
    test_ini_bad_lines_do_not_cancel_the_rest();
    test_ini_render_measures_when_it_does_not_fit();
    test_ini_removed_keys();
    test_keyboard_off_is_a_layout();
    test_defaults_are_tsconfig();
    test_presets();
    test_clamp();
    test_store_reads_shorter_payload();
    test_usb_host_used_by_every_consumer();
    test_fields_round_trip();
    test_page_mask_follows_dependencies();
    test_store_block_without_records();
    test_store_records_unknown_and_short();
    test_store_records_bad_crc_keeps_fixed_part();
    test_store_pads();
    test_store_legacy_devices();
    test_ini_joy_keys();
    test_clamp_joy_keys();
    test_joy_key_fields();
    test_custom_rom();
    test_menu_tree();
    test_rom_areas();
    test_tool_screen();
    test_at_terminal();
    test_tools_serve();
    test_pad_editor();
    test_pad_file();

    char text[kIniBytesMax];
    const uint32_t len = ini_render(Settings{}, text, sizeof(text));
    std::printf("  default settings file: %u B, keys %u\n", static_cast<unsigned>(len), static_cast<unsigned>(sizeof(Settings)));
}
