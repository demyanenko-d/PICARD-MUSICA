// SPDX-License-Identifier: MIT
// Конфигуратор-терминал: ПЗУ, выводящее только отрезки кадра, получает
// ровно сетку платы; меню платы доходит до правки и выхода с сохранением.
#include "testing.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "machine/config/config_page.h"
#include "machine/config/config_service.h"
#include "machine/config/rom_areas.h"
#include "core/memory/psram_store.h"
#include "setup/ui/config_term.h"
#include "setup/config_term_service.h"
#include "setup/config_ui.h"

#include "util/fnv1a.h"

using namespace machine::config;
using namespace setup;
using namespace setup::ui;

namespace {

uint8_t g_page[kConfigPageBytes];
TermGrid g_screen; // экран машины: то, что вывело ПЗУ

// ПЗУ: вывести выложенный кадр и отметить показанным.
void rom_show() {
    auto& h = *reinterpret_cast<TermHeader*>(g_page);
    if (h.shown == h.upd) return;
    const uint8_t* ch = g_page + kTermCharsAt;
    const uint8_t* at = g_page + kTermAttrsAt;
    const auto* sp    = reinterpret_cast<const TermSpan*>(g_page + sizeof(TermHeader));
    auto put          = [&](uint32_t r, uint32_t c, uint32_t len, bool chars) {
        for (uint32_t k = c; k < c + len; ++k) {
            g_screen.at[r][k] = at[r * kTermCols + k];
            if (chars) g_screen.ch[r][k] = ch[r * kTermCols + k];
        }
    };
    if (h.count == kTermAll) {
        for (uint32_t r = 1; r < kTermRows; ++r)
            put(r, 0, kTermCols, true);
    } else {
        for (uint32_t i = 0; i < h.count; ++i)
            put(sp[i].row, sp[i].col, sp[i].len, sp[i].kind != kTermSpanAttr);
    }
    h.shown = h.upd;
}

bool screen_is(const TermGrid& g) {
    for (uint32_t r = 1; r < kTermRows; ++r) {
        if (std::memcmp(g_screen.ch[r], g.ch[r], kTermCols) != 0 || std::memcmp(g_screen.at[r], g.at[r], kTermCols) != 0) return false;
    }
    return true;
}

void spans_rebuild_the_grid() {
    term_page_init(g_page);
    std::memset(&g_screen, 0, sizeof(g_screen));
    TermGrid g{};
    uint32_t seed = 12345, frames = 0, whole = 0;
    for (int round = 0; round < 400; ++round) {
        // Правки разного размера: точки, строки, полосы цвета.
        const uint32_t edits = round % 7 == 0 ? 300u : round % 3u + 1u;
        for (uint32_t e = 0; e < edits; ++e) {
            seed             = seed * 1103515245u + 12345u;
            const uint32_t r = (seed >> 8) % kTermRows, c = (seed >> 16) % kTermCols;
            if ((seed & 1u) != 0) g.ch[r][c] = static_cast<uint8_t>(seed >> 24);
            g.at[r][c] = static_cast<uint8_t>(seed >> 20);
        }
        CHECK(term_publish(g_page, g));
        if (reinterpret_cast<TermHeader*>(g_page)->count == kTermAll) ++whole;
        rom_show();
        ++frames;
        CHECK(screen_is(g));
        // ПЗУ ещё выводит: кадр ждёт.
        if (round == 10) {
            g.ch[5][5] ^= 1u;
            CHECK(term_publish(g_page, g));
            CHECK(!term_publish(g_page, g));
            rom_show();
            CHECK(screen_is(g));
        }
    }
    std::printf("  frames %u, whole screen %u\n", frames, whole);
}

void menu_edits_and_saves() {
    term_page_init(g_page);
    std::memset(&g_screen, 0, sizeof(g_screen));
    static ConfigUi ui;
    Settings s{};
    ui.start(s, ConfigUiHost{}, nullptr);
    TermGrid g{};
    auto step = [&](uint8_t k) {
        ui.key(k);
        ui.render(g);
        CHECK(term_publish(g_page, g));
        rom_show();
        CHECK(screen_is(g));
    };
    ui.render(g);
    CHECK(term_publish(g_page, g));
    rom_show();
    // Подменю SOUND (третий пункт), флаг GS - третьим после BACK, за VOLUME и AUTO VOLUME.
    for (int i = 0; i < 2; ++i)
        step(10);
    step(13);
    step(10);
    step(10);
    const uint8_t gs = s.gs;
    step(13);
    CHECK(ui.draft().gs != gs);
    CHECK(ui.exit() == ConfigUiExit::None);
    // Назад и сохранение по S.
    step(27);
    step('s');
    CHECK(ui.exit() == ConfigUiExit::Save);
}

// DISK SYSTEM в DIVMMC и обратно в NONE: принуждение settings_clamp (карта
// DivMMC, сигнал сброса) уходит вместе с выбором, черновик равен
// сохранённому, ни одно поле не подсвечено изменённым.
void menu_clamp_not_in_draft() {
    // DIVMMC выбирается только с ПЗУ DivMMC: выбранное к записи тоже годится.
    static std::vector<uint8_t> stage(soundsinth::memory::kRomStageBytes);
    machine::config::rom_stage_attach(stage.data());
    machine::config::rom_stage_put(platform::RomArea::Divmmc, "ESXMMC.BIN");
    static ConfigUi ui;
    const Settings saved{};
    ui.start(saved, ConfigUiHost{}, nullptr);
    // MACHINE, DISK SYSTEM - первым после BACK.
    for (const uint8_t k : {13, 13, 10, 13}) {
        ui.key(k);
    }
    CHECK(ui.draft().disksys != saved.disksys);
    for (const uint8_t k : {13, 11, 13}) {
        ui.key(k);
    }
    const Settings& d = ui.draft();
    CHECK(d.disksys == saved.disksys && d.divmmc_card1 == saved.divmmc_card1 && d.reset_signal == saved.reset_signal);

    // Без ПЗУ DivMMC (во флеше ПК его нет) DIVMMC не выбирается, окно стоит.
    machine::config::rom_stage_drop();
    if (machine::config::rom_image(platform::RomArea::Divmmc) == nullptr) {
        ui.start(saved, ConfigUiHost{}, nullptr);
        for (const uint8_t k : {13, 13, 10, 13}) {
            ui.key(k);
        }
        CHECK(ui.draft().disksys == saved.disksys);
    }
}

// Курсор меню на краю стоит, а не уходит на другой конец; влево и вправо -
// в начало и конец. Одинаковые экраны - одинаковое место курсора.
void menu_stops_at_edges() {
    static ConfigUi ui;
    const auto screen = [&](const char* keys) {
        ui.start(Settings{}, ConfigUiHost{}, nullptr);
        for (const char* k = keys; *k != 0; ++k)
            ui.key(static_cast<uint8_t>(*k));
        TermGrid g{};
        ui.render(g);
        return util::fnv1a(util::kFnvSeed, reinterpret_cast<const uint8_t*>(&g), sizeof(g));
    };
    const std::string down(40, '\x0a');
    const std::string up(40, '\x0b');
    CHECK_EQ(screen("\x09"), screen(down.c_str()));
    CHECK_EQ(screen((down + "\x0a").c_str()), screen(down.c_str()));
    CHECK_EQ(screen("\x0b"), screen(""));
    CHECK_EQ(screen((down + "\x08").c_str()), screen(""));
    CHECK_EQ(screen((down + up).c_str()), screen(""));
    CHECK(screen("\x09") != screen(""));
}

// ПЗУ: нажатие в кольцо страницы.
void rom_key(uint8_t k) {
    auto& h                       = *reinterpret_cast<TermHeader*>(g_page);
    h.keys[h.req % kTermKeySlots] = k;
    h.req                         = static_cast<uint8_t>(h.req + 1u);
}

// Служба платы целиком: reserve, begin, serve по оборотам цикла, а ПЗУ
// показывает кадр раз в K оборотов. После затишья экран машины - тот же,
// что у меню, которое получило те же нажатия напрямую.
void service_serves_frames() {
    using setup::config_term_begin;
    using setup::config_term_on;
    using setup::config_term_reserve;
    using setup::config_term_serve;
    // Нет памяти - нет экрана.
    config_term_reserve(nullptr);
    CHECK(!config_term_begin(g_page));
    CHECK(!config_term_on());
    CHECK(config_term_serve(g_page) == ConfigUiExit::None);

    static std::vector<uint64_t> mem(setup::kTermMemBytes / sizeof(uint64_t) + 1u);
    static const uint8_t kKeys[] = {10, 10, 13, 13, 27};
    for (const uint32_t every : {1u, 3u, 10u}) {
        std::memset(&g_screen, 0, sizeof(g_screen));
        config_term_reserve(mem.data());
        CHECK(config_term_begin(g_page));
        CHECK(config_term_on());
        static ConfigUi ref;
        ref.start(machine::config::settings(), ConfigUiHost{}, nullptr);
        TermGrid g{};
        uint32_t turn = 0;
        auto serve    = [&](uint32_t n) {
            for (uint32_t i = 0; i < n; ++i, ++turn) {
                CHECK(config_term_serve(g_page) == ConfigUiExit::None);
                if (turn % every == 0) rom_show();
            }
        };
        // Первый кадр - до любого нажатия.
        serve(3u * every + 3u);
        ref.render(g);
        CHECK(screen_is(g));
        // Нажатия чаще показа: кадр ждёт, пока ПЗУ выводит прошлый.
        for (const uint8_t k : kKeys) {
            rom_key(k);
            ref.key(k);
            serve(2);
        }
        serve(3u * every + 3u);
        ref.render(g);
        std::printf("  ROM shows every %u turns: screen matches %d\n", every, screen_is(g));
        CHECK(screen_is(g));
        rom_key('s');
        CHECK(config_term_serve(g_page) == ConfigUiExit::Save);
    }
}

// Экраны меню по сценариям render_all.sh (стенд cfgrun): нажатия от
// главного экрана, хеш FNV-1a сетки после них. Настройки и файлы - как у
// стенда. Экраны инструментов рисует tools_view, их здесь нет. Хеш сменился
// - тест называет сценарий и новое число; обновлять после просмотра снимка
// (sh tmp/claude/cfgrun/render_all.sh).
// Клавиши: D вниз, U вверх, L влево, R вправо, E ввод, X ESC.
struct Screen {
    const char* name;
    const char* keys;
    uint32_t hash;
};
// clang-format off
const Screen kScreens[] = {
    {"01_main",                  "", 0x39c7c9e3u},
    {"02_machine",               "E", 0xcf6db7fcu},
    {"03_disk_system",           "EE", 0x323a79a9u},
    {"04_machine_rom",           "EDDE", 0x085e6142u},
    {"05_rom_file_media",        "EDDDE", 0x2eb01a67u},
    {"05f_rom_file_dialog_keys", "EDDDEEDDDDD", 0xe6af7285u},
    {"06_storage",               "DE", 0x8e8a5be8u},
    {"07_storage_sd_speed",      "DEDDDDDDDE", 0x30b45393u},
    {"11_sound",                 "DDE", 0xcc67bc86u},
    {"12_sound_ay_emulation",    "DDEDDDE", 0x8f27f3dfu},
    {"12b_sound_ay_stereo",      "DDEDDDDE", 0xe108ac75u},
    {"13_player",                "DDEDDDDDDDE", 0x697407e9u},
    {"13b_player_mod_panning",   "DDEDDDDDDDEDE", 0x80536ceau},
    {"15_keyboard",              "DDDE", 0x2e67c99fu},
    {"15b_keyboard_mod",         "DDDEDE", 0x7963f0f1u},
    {"16_keyboard_joystick",     "DDDEDDDDDDE", 0x8c3a9a22u},
    {"17_mouse",                 "DDDDE", 0x03a0e1cau},
    {"17b_mouse_speed",          "DDDDEDE", 0xd12aa8cfu},
    {"18_gamepad",               "DDDDDE", 0x22269c95u},
    {"19_wifi",                  "DDDDDDE", 0xf3f01e63u},
    {"19b_wifi_network",         "DDDDDDEDE", 0x061c7eb4u},
    {"20_board",                 "DDDDDDDDE", 0xa47a8a28u},
    {"21_psram_clock",           "DDDDDDDDEDDDE", 0x9c902389u},
};
// clang-format on

uint8_t key_code(char c) {
    switch (c) {
        case 'D':
            return 10;
        case 'U':
            return 11;
        case 'L':
            return 8;
        case 'R':
            return 9;
        case 'X':
            return 27;
        default:
            return 13;
    }
}

void menu_screens_golden() {
    // Образы ПЗУ ждут в зоне PSRAM; без неё пункты ROM IMAGES недоступны.
    static std::vector<uint8_t> stage(soundsinth::memory::kRomStageBytes);
    machine::config::rom_stage_attach(stage.data());
    // Прошитые слоты - свои имена в выборе ПЗУ, независимо от порядка тестов.
    static uint8_t sector[platform::kRomSectorBytes];
    machine::config::rom_stage_drop();
    machine::config::rom_stage_put(platform::RomArea::Slot1, "PENTAGON.ROM");
    machine::config::rom_stage_put(platform::RomArea::Slot2, "QUORUM.ROM");
    machine::config::rom_stage_commit();
    machine::config::rom_stage_apply(sector);
    Settings s{};
    s.disksys         = static_cast<uint8_t>(DiskSys::TrDos);
    s.keyboard_layout = static_cast<uint8_t>(Layout::Picard);
    s.wifi            = 1;
    s.usb_mouse       = 1;
    std::strcpy(s.wifi_ssid, "HOME");
    static ConfigUi ui;
    static TermGrid g;
    uint32_t bad = 0;
    for (const Screen& sc : kScreens) {
        ui.start(s, ConfigUiHost{}, nullptr);
        for (const char* k = sc.keys; *k != 0; ++k) {
            ui.key(key_code(*k));
            ui.poll();
        }
        std::memset(&g, 0, sizeof(g));
        ui.render(g);
        const uint32_t h = util::fnv1a(util::kFnvSeed, reinterpret_cast<const uint8_t*>(&g), sizeof(g));
        if (h != sc.hash) {
            std::printf("  screen %s: hash %08X, expected %08X\n", sc.name, h, sc.hash);
            ++bad;
        }
    }
    CHECK_EQ(bad, 0u);
}

// Сброс машины кнопкой в конфигураторе: ПЗУ стартует заново, чистит экран,
// поднимает счётчик стартов и ждёт кадр. Служба обязана прислать экран
// целиком, а не разность к следующему нажатию.
void service_resends_after_rom_restart() {
    using setup::config_term_begin;
    using setup::config_term_reserve;
    using setup::config_term_serve;
    static std::vector<uint64_t> mem(setup::kTermMemBytes / sizeof(uint64_t) + 1u);
    std::memset(&g_screen, 0, sizeof(g_screen));
    config_term_reserve(mem.data());
    CHECK(config_term_begin(g_page));
    for (int i = 0; i < 4; ++i) {
        CHECK(config_term_serve(g_page) == ConfigUiExit::None);
        rom_show();
    }
    static ConfigUi ref;
    ref.start(machine::config::settings(), ConfigUiHost{}, nullptr);
    TermGrid g{};
    ref.render(g);
    CHECK(screen_is(g));
    // Сброс: экран пуст, ПЗУ отметилось стартом.
    std::memset(&g_screen, 0, sizeof(g_screen));
    ++g_page[kTermStartsAt];
    for (int i = 0; i < 4; ++i) {
        CHECK(config_term_serve(g_page) == ConfigUiExit::None);
        rom_show();
    }
    std::printf("  after a ROM restart the screen is whole: %d\n", screen_is(g));
    CHECK(screen_is(g));
}

} // namespace

void run_config_term_tests() {
    std::printf("config: terminal page and the board menu\n");
    spans_rebuild_the_grid();
    menu_edits_and_saves();
    menu_clamp_not_in_draft();
    menu_stops_at_edges();
    service_serves_frames();
    service_resends_after_rom_restart();
    menu_screens_golden();
}
