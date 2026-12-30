// SPDX-License-Identifier: MIT
// Страницы ответов клавиатуры и мыши: то, что плата отдаёт на чтение порта,
// не считая ничего в цикле шины. Индекс страницы - старшая половина адреса,
// её же дописывает склейщик; здесь проверяется, что по этому индексу лежит
// верный байт.

#include "testing.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>

#include "devices/hal/host_signals.h"
#include "devices/hid/joystick.h"
#include "devices/hid/keyboard.h"
#include "devices/hid/fkey_map.h"
#include "devices/hid/host_keys.h"
#include "devices/hid/logitech_fn.h"
#include "devices/hid/mouse.h"
#include "devices/hid/pad_profile.h"
#include "devices/hid/report_map.h"
#include "devices/hid/usb_map.h"

using namespace devices::hid;

// Счётчики подставной таблицы ответов (test_sd_spi_emu.cpp): страницы
// ставятся и снимаются там, а проверяет их тест клавиатуры.
// Что плата отдаёт на чтение порта. 0xFF - не отвечает.
uint8_t test_z80_port_read_value(uint8_t port);

extern uint32_t g_port_page_sets[256];
extern uint32_t g_port_clears[256];
extern const uint8_t* g_port_last_page;

// Часы теста: их двигает сам тест, иначе правила по времени (полсекунды
// на обмен кнопок) не проверить.
extern uint32_t g_test_time_us;

// Линий сброса и NMI на ПК нет, поэтому контракт закрывается счётчиками:
// проверяется, что сигнал уходит на нажатие и не повторяется, пока
// клавиша держится.
namespace {
int s_reset_requests  = 0;
int s_nmi_requests    = 0;
int s_hard_requests   = 0;
int s_config_requests = 0;
int s_music_stops     = 0;
int s_drive_swaps     = 0;
} // namespace

void devices::hal::host_reset_request() {
    ++s_reset_requests;
}

bool devices::hal::host_reset_allowed() {
    return true;
}

void devices::hal::host_nmi_request() {
    ++s_nmi_requests;
}

void devices::hal::host_hard_reset_request() {
    ++s_hard_requests;
}

void devices::hal::host_configurator_request() {
    ++s_config_requests;
}

void devices::hal::host_music_stop_request() {
    ++s_music_stops;
}

void devices::hal::host_drive_swap_request() {
    ++s_drive_swaps;
}

namespace {

// Как читает машина: в старшей половине адреса нули на выбранных
// полустроках.
uint8_t kbd_read(uint8_t hi) {
    return keyboard_page()[hi];
}

void keyboard_tests() {
    keyboard_reset();

    // Ничего не нажато - любая выборка отвечает поднятыми разрядами.
    CHECK_EQ(kbd_read(0xfe), 0xff);
    CHECK_EQ(kbd_read(0x00), 0xff);
    CHECK_EQ(kbd_read(0x7f), 0xff);

    // CAPS SHIFT - полустрока A8, разряд 0.
    keyboard_set_key(0, 0, true);
    CHECK_EQ(kbd_read(0xfe), 0xfe); // A8 опущен - клавиша видна
    CHECK_EQ(kbd_read(0xfd), 0xff); // выбрана другая полустрока
    CHECK_EQ(kbd_read(0x00), 0xfe); // все полустроки разом

    // Разряды 5..7 не гаснут ни при какой нажатой клавише.
    keyboard_set_key(0, 4, true);
    CHECK_EQ(static_cast<uint8_t>(kbd_read(0xfe) & kKeyboardIdleMask), kKeyboardIdleMask);
    CHECK_EQ(kbd_read(0xfe), 0xee);

    // Объединение: клавиши из разных полустрок складываются И.
    keyboard_reset();
    keyboard_set_key(3, 0, true);   // "1", полустрока A11
    keyboard_set_key(4, 0, true);   // "0", полустрока A12
    CHECK_EQ(kbd_read(0xf7), 0xfe); // только A11
    CHECK_EQ(kbd_read(0xef), 0xfe); // только A12
    CHECK_EQ(kbd_read(0xe7), 0xfe); // обе сразу, клавиши в одном разряде
    CHECK_EQ(kbd_read(0xfb), 0xff); // ни одной из них

    keyboard_set_key(3, 1, true); // "2"
    CHECK_EQ(kbd_read(0xf7), 0xfc);
    CHECK_EQ(kbd_read(0xe7), 0xfc); // "0" в разряде 0 уже опущен

    // Отпускание возвращает разряд.
    keyboard_set_key(3, 0, false);
    keyboard_set_key(3, 1, false);
    CHECK_EQ(kbd_read(0xf7), 0xff);

    // Матрица целиком: старшие разряды строк дописываются сами.
    const uint8_t rows[kKeyboardRows] = {0x1e, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x0f};
    keyboard_set_rows(rows);
    CHECK_EQ(kbd_read(0xfe), 0xfe);
    CHECK_EQ(kbd_read(0x7f), 0xef);
    CHECK_EQ(kbd_read(0x7e), 0xee);

    keyboard_reset();
    CHECK_EQ(kbd_read(0x7e), 0xff);

    // Страница выровнена на 256: склейщик дописывает младший байт адреса, а
    // не складывает, и страница со сдвигом отвечала бы чужими байтами.
    CHECK_EQ(reinterpret_cast<uintptr_t>(keyboard_page()) & 0xffu, 0u);
}

void mouse_tests() {
    mouse_reset();

    CHECK_EQ(mouse_page()[kMouseHiX], 0x00);
    CHECK_EQ(mouse_page()[kMouseHiY], 0x00);
    CHECK_EQ(mouse_page()[kMouseHiButtons], kMouseButtonsIdle);

    // Незанятые сочетания старшего байта отвечают как неподведённая шина.
    CHECK_EQ(mouse_page()[0x00], 0xff);
    CHECK_EQ(mouse_page()[0xfc], 0xff);

    mouse_move(5, -3);
    CHECK_EQ(mouse_page()[kMouseHiX], 5);
    CHECK_EQ(mouse_page()[kMouseHiY], 253);

    // Счётчики бегут по кругу: программа следит за переполнением сама.
    mouse_move(-10, 10);
    CHECK_EQ(mouse_page()[kMouseHiX], 251);
    CHECK_EQ(mouse_page()[kMouseHiY], 7);

    // Разряды: 0 левая, 1 правая, 2 средняя; ноль - нажата.
    mouse_set_buttons(static_cast<uint8_t>(kMouseButtonsIdle & ~kMouseButtonLeft));
    CHECK_EQ(mouse_page()[kMouseHiButtons], 0xfe);
    // Кнопки лежат отдельно от координат.
    CHECK_EQ(mouse_page()[kMouseHiX], 251);

    mouse_set_buttons(static_cast<uint8_t>(kMouseButtonsIdle & ~kMouseButtonRight));
    CHECK_EQ(mouse_page()[kMouseHiButtons], 0xfd);

    mouse_set_buttons(kMouseButtonsIdle);
    CHECK_EQ(mouse_page()[kMouseHiButtons], 0xff);

    // Колесо - старшая половина байта. До первого щелчка она в единицах,
    // поэтому шаг вверх её обнуляет.
    mouse_wheel(1);
    CHECK_EQ(mouse_page()[kMouseHiButtons], 0x0f);
    mouse_wheel(-1);
    CHECK_EQ(mouse_page()[kMouseHiButtons], 0xff);
    mouse_wheel(-1);
    CHECK_EQ(mouse_page()[kMouseHiButtons], 0xef);
    // Нажатие и щелчок не затирают друг друга.
    mouse_set_buttons(static_cast<uint8_t>(kMouseButtonsIdle & ~kMouseButtonMiddle));
    CHECK_EQ(mouse_page()[kMouseHiButtons], 0xeb);
    mouse_wheel(1);
    CHECK_EQ(mouse_page()[kMouseHiButtons], 0xfb);
    mouse_set_buttons(kMouseButtonsIdle);
    CHECK_EQ(mouse_page()[kMouseHiButtons], 0xff);

    CHECK_EQ(reinterpret_cast<uintptr_t>(mouse_page()) & 0xffu, 0u);
}

void joystick_tests() {
    joystick_reset();
    CHECK_EQ(joystick_state(), 0);

    joystick_set_pad(0, kJoyUp | kJoyFire);
    CHECK_EQ(joystick_state(), static_cast<uint8_t>(kJoyUp | kJoyFire));

    // Противоположные направления разом не отдаются.
    joystick_set_pad(0, kJoyLeft | kJoyRight);
    CHECK_EQ(joystick_state(), 0);
    joystick_set_pad(0, kJoyUp | kJoyDown | kJoyFire);
    CHECK_EQ(joystick_state(), kJoyFire);

    joystick_reset();
    CHECK_EQ(joystick_state(), 0);
}

// --- Дескрипторы, на которых проверяется разбор ---

// clang-format off

// Мышь С НОМЕРАМИ ОТЧЁТОВ - та самая беда, которую видно на плате:
// комбо-приёмник шлёт шесть байт, первый из них номер, и раскладка
// загрузочной мыши к нему неприменима.
const uint8_t kMouseWithId[] = {
    0x05, 0x01,       // Usage Page (Generic Desktop)
    0x09, 0x02,       // Usage (Mouse)
    0xa1, 0x01,       // Collection (Application)
    0x85, 0x01,       //   Report ID (1)
    0x09, 0x01,       //   Usage (Pointer)
    0xa1, 0x00,       //   Collection (Physical)
    0x05, 0x09,       //     Usage Page (Button)
    0x19, 0x01, 0x29, 0x03,
    0x15, 0x00, 0x25, 0x01,
    0x95, 0x03, 0x75, 0x01,
    0x81, 0x02,       //     Input - три кнопки по разряду
    0x95, 0x01, 0x75, 0x05,
    0x81, 0x01,       //     Input (Constant) - добивка до байта
    0x05, 0x01,       //     Usage Page (Generic Desktop)
    0x09, 0x30, 0x09, 0x31,
    0x15, 0x81, 0x25, 0x7f,
    0x75, 0x08, 0x95, 0x02,
    0x81, 0x06,       //     Input - X и Y по байту со знаком
    0xc0,
    0xc0
};

// Геймпад: оси 0..255, шляпка на восемь положений, восемь кнопок.
// Раскладка нарочно не такая, как у мыши: X в нулевом байте, кнопки в
// третьем. Жёсткие смещения тут ошиблись бы, разбор - нет.
const uint8_t kGamepad[] = {
    0x05, 0x01,       // Usage Page (Generic Desktop)
    0x09, 0x05,       // Usage (Game Pad)
    0xa1, 0x01,       // Collection (Application)
    0x09, 0x01,       //   Usage (Pointer)
    0xa1, 0x00,       //   Collection (Physical)
    0x09, 0x30, 0x09, 0x31,
    0x15, 0x00, 0x26, 0xff, 0x00,
    0x75, 0x08, 0x95, 0x02,
    0x81, 0x02,       //     Input - X и Y, 0..255
    0xc0,
    0x09, 0x39,       //   Usage (Hat switch)
    0x15, 0x00, 0x25, 0x07,
    0x75, 0x04, 0x95, 0x01,
    0x81, 0x42,       //   Input с нулевым состоянием
    0x75, 0x04, 0x95, 0x01,
    0x81, 0x01,       //   Input (Constant) - добивка полубайта
    0x05, 0x09,       //   Usage Page (Button)
    0x19, 0x01, 0x29, 0x08,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08,
    0x81, 0x02,       //   Input - восемь кнопок
    0xc0
};
// clang-format on

// Загрузочный отчёт клавиатуры: модификаторы, запас, шесть кодов.
void kbd_report(uint8_t mods, uint8_t a = 0, uint8_t b = 0) {
    const ReportMap none;
    const uint8_t r[8] = {mods, 0, a, b, 0, 0, 0, 0};
    usb_map_keyboard(none, r, sizeof(r));
}

void usb_map_tests() {
    keyboard_reset();

    // A - полустрока A9, разряд 0.
    kbd_report(0, 0x04);
    CHECK_EQ(keyboard_page()[0xfd], 0xfe);
    CHECK_EQ(keyboard_page()[0xfe], 0xff);

    // Отпускание приходит отчётом без кода.
    kbd_report(0);
    CHECK_EQ(keyboard_page()[0xfd], 0xff);

    // Shift - это CAPS SHIFT, полустрока A8.
    kbd_report(0x02);
    CHECK_EQ(keyboard_page()[0xfe], 0xfe);
    // Ctrl - SYMBOL SHIFT, полустрока A15 разряд 1.
    kbd_report(0x01);
    CHECK_EQ(keyboard_page()[0x7f], 0xfd);

    // Стрелка влево - CAPS SHIFT и 5.
    kbd_report(0, 0x50);
    CHECK_EQ(keyboard_page()[0xfe], 0xfe);
    CHECK_EQ(keyboard_page()[0xf7], 0xef);
    CHECK_EQ(keyboard_page()[0xf6], 0xee);

    // Больше шести клавиш: матрица не отдаётся, состояние прежнее.
    const ReportMap none;
    const uint8_t rollover[8] = {0, 0, 1, 1, 1, 1, 1, 1};
    usb_map_keyboard(none, rollover, sizeof(rollover));
    CHECK_EQ(keyboard_page()[0xfe], 0xfe);

    kbd_report(0);
    CHECK_EQ(keyboard_page()[0x00], 0xff);
}

// Стрелки джойстиком занимают порт 0x1F. На машине со своим Kempston два
// отвечающих на одном чтении - это мусор под чтением, поэтому режим
// спрашивает настройку, а не включается сам по себе.
void key_mode_takes_port_without_gamepad() {
    keyboard_reset();
    joystick_reset();
    usb_map_keyboard_release_all();
    usb_map_set_key_mode(KeyMode::Normal);
    kbd_report(0);

    // Пульт выключен настройкой: Win+F2 всё равно отдаёт стрелки портом
    // Kempston - режим для того и нужен, когда пульта нет.
    joystick_set_allowed(false);
    kbd_report(0x08, 0x3b); // Win+F2
    kbd_report(0);
    CHECK(usb_map_key_mode() == KeyMode::KempstonArrows);
    kbd_report(0, 0x52); // стрелка вверх
    CHECK_EQ(test_z80_port_read_value(kJoystickPort), kJoyUp);
    kbd_report(0, 0x28); // Enter - огонь
    CHECK_EQ(test_z80_port_read_value(kJoystickPort), kJoyFire);
    kbd_report(0);

    // Обычный режим - порт отпускается, пульта нет.
    usb_map_set_key_mode(KeyMode::Normal);
    CHECK_EQ(test_z80_port_read_value(kJoystickPort), 0xff);
    joystick_set_allowed(true);
    joystick_reset();
}

// Любой сброс снимает быстрый режим: F12, Ctrl+Alt+Del, Win+F12.
void key_mode_drops_on_any_reset() {
    keyboard_reset();
    joystick_reset();
    usb_map_keyboard_release_all();
    usb_map_set_key_mode(KeyMode::Normal);
    kbd_report(0);
    const uint8_t combos[3][2] = {{0x00, 0x45}, {0x05, 0x4c}, {0x08, 0x45}}; // F12, Ctrl+Alt+Del, Win+F12
    for (const auto& c : combos) {
        kbd_report(0x08, 0x3b); // Win+F2
        kbd_report(0);
        CHECK(usb_map_key_mode() == KeyMode::KempstonArrows);
        kbd_report(c[0], c[1]);
        kbd_report(0);
        CHECK(usb_map_key_mode() == KeyMode::Normal);
    }
    joystick_reset();
}

void mouse_boot_tests() {
    // Загрузочная мышь приходит такой же картой, как разобранная, - жёстких
    // раскладок в переводе не осталось ни одной.
    ReportMap map;
    map = kBootMouseMap;
    CHECK_EQ(static_cast<int>(map.button_count), 3);
    CHECK(map.axis[static_cast<uint8_t>(Axis::X)].present());

    mouse_reset();
    const uint8_t m[4] = {0x01, 5, 3, 0};
    usb_map_mouse(map, m, sizeof(m));
    CHECK_EQ(mouse_page()[kMouseHiButtons], static_cast<uint8_t>(0xff & ~kMouseButtonLeft));
    CHECK_EQ(mouse_page()[kMouseHiX], 5);
    CHECK_EQ(mouse_page()[kMouseHiY], 253); // Y у Kempston растёт вверх
}

// Быстрая мышь (опрос 1000 Гц и больше) за кадр шлёт много отчётов: счётчик
// Kempston за промежуток между чтениями программы не сдвигается больше чем на
// 127, иначе разность читается движением назад. 20 отчётов по +100 подряд -
// сдвиг положительный и в байте.
void mouse_pace_tests() {
    usb_map_set_mouse(MouseTuning{4, false});
    mouse_reset();
    const uint8_t fast[4] = {0x00, 100, 0, 0};
    for (int i = 0; i < 20; ++i)
        usb_map_mouse(kBootMouseMap, fast, sizeof(fast));
    const auto moved = static_cast<int8_t>(mouse_page()[kMouseHiX]);
    CHECK(moved > 0);
    // Верхняя граница: отчёты раз в 1 мс две секунды, чтение раз в кадр
    // Пентагона 20.48 мс, с опозданием до 25 мс и раз в два и три кадра -
    // разность всегда 1..127. Часы потом возвращаются: время журнала у
    // тестов дальше прежнее.
    const auto clock_from          = g_test_time_us;
    static const uint32_t kReads[] = {20480u, 25000u, 40960u, 61440u};
    for (const uint32_t read_us : kReads) {
        usb_map_set_mouse(MouseTuning{4, false});
        mouse_reset();
        uint8_t last  = mouse_page()[kMouseHiX];
        uint32_t next = g_test_time_us + read_us;
        bool ok       = true;
        for (int i = 0; i < 2000; ++i) {
            g_test_time_us += 1000u;
            usb_map_mouse(kBootMouseMap, fast, sizeof(fast));
            if (g_test_time_us >= next) {
                const auto d  = static_cast<int8_t>(static_cast<uint8_t>(mouse_page()[kMouseHiX] - last));
                ok            = ok && d > 0;
                last          = mouse_page()[kMouseHiX];
                next         += read_us;
            }
        }
        CHECK(ok);
    }
    g_test_time_us = clock_from + 2u * 2000u * 1000u;
}

// Колесо из отчёта: дескриптор приёмника 8564:1000 с платы (119 Б, номер
// отчёта 1, колесо третьим байтом). Щелчок вверх - +1 в старшей тетраде
// 0xFADF, как у Unreal (input.cpp, wheel_delta > 0 - +0x10); кнопки в младшей
// тетраде не задеваются, отчёт мультимедиа (номер 2) мышь не трогает.
void mouse_wheel_report_tests() {
    static const uint8_t kDesc[] = {
        0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x01, 0x09, 0x01, 0xa1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00, 0x25, 0x01, 0x95, 0x05,
        0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x03, 0x81, 0x01, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08,
        0x95, 0x03, 0x81, 0x06, 0x05, 0x0c, 0x0a, 0x38, 0x02, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0, 0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x02, 0x15,
        0x00, 0x26, 0x3c, 0x04, 0x19, 0x00, 0x2a, 0x3c, 0x04, 0x95, 0x01, 0x75, 0x10, 0x81, 0x00, 0xc0, 0x05, 0x01, 0x09, 0x80, 0xa1, 0x01, 0x85, 0x03,
        0x05, 0x01, 0x19, 0x81, 0x29, 0x83, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x03, 0x81, 0x06, 0x75, 0x01, 0x95, 0x05, 0x81, 0x01, 0xc0,
    };
    ReportMap map;
    CHECK(report_map_build(kDesc, sizeof(kDesc), map));
    usb_map_set_mouse(MouseTuning{4, false});
    mouse_reset();
    const uint8_t up[6]   = {0x01, 0x00, 0x00, 0x00, 0x01, 0x00};
    const uint8_t down[6] = {0x01, 0x00, 0x00, 0x00, 0xff, 0x00};
    const uint8_t five[6] = {0x01, 0x01, 0x00, 0x00, 0x05, 0x00};
    const uint8_t vol[3]  = {0x02, 0xe9, 0x00};
    const auto clock_from = g_test_time_us;
    usb_map_mouse(map, up, sizeof(up));
    CHECK_EQ(mouse_page()[kMouseHiButtons] & kMouseWheelMask, 0x00); // 0xF0 + 0x10
    g_test_time_us += 100u * 1000u;
    usb_map_mouse(map, down, sizeof(down));
    CHECK_EQ(mouse_page()[kMouseHiButtons] & kMouseWheelMask, 0xf0);
    g_test_time_us += 100u * 1000u;
    // Пять разом: в очереди четыре, в порт - по одному раз в 45 мс.
    usb_map_mouse(map, five, sizeof(five));
    CHECK_EQ(mouse_page()[kMouseHiButtons], 0x0e);
    for (uint32_t i = 0; i < 100; ++i) {
        g_test_time_us += 2000u;
        usb_map_mouse_tick();
        if (i == 20) CHECK_EQ(mouse_page()[kMouseHiButtons], 0x0e);
        if (i == 24) CHECK_EQ(mouse_page()[kMouseHiButtons], 0x1e);
    }
    CHECK_EQ(mouse_page()[kMouseHiButtons], 0x3e);
    usb_map_mouse(map, vol, sizeof(vol));
    CHECK_EQ(mouse_page()[kMouseHiButtons], 0x3e);
    CHECK_EQ(mouse_page()[kMouseHiX], 0);

    // Дребезг: каждый третий щелчок - обратный, через 9 мс. Порт идёт только
    // в сторону вращения, а разворот без паузы виден за десяток щелчков.
    usb_map_set_mouse(MouseTuning{4, false});
    uint8_t was = 0;
    uint32_t n[2][2]{}; // вниз, вверх: щелчков порта в ту же сторону, в другую
    for (uint32_t i = 0; i < 180; ++i) {
        g_test_time_us  += 9000u;
        const bool turn  = i >= 90u;
        usb_map_mouse(map, (i % 3u == 2u) != turn ? up : down, sizeof(up));
        const uint8_t now = mouse_page()[kMouseHiButtons] & kMouseWheelMask;
        if (i % 90u >= 12u && now != was) ++n[turn ? 1 : 0][(static_cast<uint8_t>(now - was) == 0x10) != turn ? 1 : 0];
        was = now;
    }
    CHECK(n[0][0] >= 12u && n[1][0] >= 12u);
    CHECK_EQ(n[0][1], 0u);
    CHECK_EQ(n[1][1], 0u);
    // Исправное колесо: разворот идёт в порт со следующим шагом.
    usb_map_set_mouse(MouseTuning{4, false});
    was = mouse_page()[kMouseHiButtons] & kMouseWheelMask;
    for (const uint8_t* r : {up, up, down}) {
        g_test_time_us += 50000u;
        usb_map_mouse(map, r, sizeof(up));
    }
    CHECK_EQ(mouse_page()[kMouseHiButtons] & kMouseWheelMask, (was + 0x10) & kMouseWheelMask);
    g_test_time_us = clock_from;
}

// Вторая мышь не сбрасывает порт первой: координаты без скачка.
void mouse_second_attach_tests() {
    mouse_detach();
    mouse_reset();
    mouse_attach();
    mouse_move(10, 5);
    mouse_attach();
    CHECK_EQ(mouse_page()[kMouseHiX], 10);
    CHECK_EQ(mouse_page()[kMouseHiY], 5);
    mouse_detach();
}

// Абсолютные оси (планшет, мышь виртуальной машины): положение, а не
// приращение. Первый отчёт - только положение, дальше разность: весь
// диапазон 0..32767 - 256 отсчётов. Раньше курсор упирался в +127.
void mouse_absolute_tests() {
    usb_map_set_mouse(MouseTuning{4, false});
    mouse_reset();
    ReportMap map{};
    map.button_count = 1;
    Field x{};
    x.bit_size           = 16;
    x.bit_offset         = 8;
    x.logical_min        = 0;
    x.logical_max        = 32767;
    Field y              = x;
    y.bit_offset         = 24;
    map.field(Axis::X)   = x;
    map.field(Axis::Y)   = y;
    map.absolute         = 3;
    const uint8_t at1[5] = {0x00, 0x80, 0x3e, 0x00, 0x40}; // 16000, 16384
    const uint8_t at2[5] = {0x00, 0x00, 0x3f, 0x00, 0x40}; // 16128, 16384
    usb_map_mouse(map, at1, sizeof(at1));
    CHECK_EQ(mouse_page()[kMouseHiX], 0);
    usb_map_mouse(map, at2, sizeof(at2));
    CHECK_EQ(mouse_page()[kMouseHiX], 1);
    CHECK_EQ(mouse_page()[kMouseHiY], 0);
    // Медленно: 100 отчётов по 50 единиц - 5000 из 32768, то есть 39 отсчётов.
    usb_map_mouse_attached();
    mouse_reset();
    for (int i = 0; i <= 100; ++i) {
        const auto v        = static_cast<uint16_t>(8000 + 50 * i);
        const uint8_t r[5]  = {0x00, static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), 0x00, 0x40};
        g_test_time_us     += 8000u; // опрос 125 Гц
        usb_map_mouse(map, r, sizeof(r));
    }
    CHECK_EQ(mouse_page()[kMouseHiX], 39);

    // Скорость 8 к абсолютной оси не применяется, и резкий ход через всё
    // поле догоняется следующими отчётами: 0 -> 32767 даёт 255 отсчётов.
    const auto clock_from = g_test_time_us;
    usb_map_set_mouse(MouseTuning{8, false});
    usb_map_mouse_attached();
    mouse_reset();
    const uint8_t left_edge[5]  = {0x00, 0x00, 0x00, 0x00, 0x40};
    const uint8_t right_edge[5] = {0x00, 0xff, 0x7f, 0x00, 0x40};
    usb_map_mouse(map, left_edge, sizeof(left_edge));
    for (int i = 0; i < 20; ++i) {
        g_test_time_us += 20000u;
        usb_map_mouse(map, right_edge, sizeof(right_edge));
    }
    std::printf("  absolute edge to edge at speed 8: x %u\n", mouse_page()[kMouseHiX]);
    CHECK_EQ(mouse_page()[kMouseHiX], 255);
    // Вне Logical Max (Null State) - не положение: курсор стоит.
    const uint8_t null_state[5]  = {0x00, 0xff, 0xff, 0x00, 0x40};
    g_test_time_us              += 20000u;
    usb_map_mouse(map, null_state, sizeof(null_state));
    CHECK_EQ(mouse_page()[kMouseHiX], 255);
    g_test_time_us = clock_from;
    usb_map_set_mouse(MouseTuning{});
}

// Скорость и перестановка кнопок из настроек. Скорость считается в
// четвертях до обрезки байтом: иначе быстрое движение заворачивалось бы
// вместо упора в предел счётчика.
void mouse_tuning_tests() {
    ReportMap map;
    map = kBootMouseMap;

    // Вдвое быстрее: приращение удваивается.
    usb_map_set_mouse(MouseTuning{8, false});
    mouse_reset();
    const uint8_t fast[4] = {0x00, 5, 3, 0};
    usb_map_mouse(map, fast, sizeof(fast));
    CHECK_EQ(mouse_page()[kMouseHiX], 10);
    CHECK_EQ(mouse_page()[kMouseHiY], 250);

    // Вдвое медленнее: приращение делится, остаток отбрасывается.
    usb_map_set_mouse(MouseTuning{2, false});
    mouse_reset();
    usb_map_mouse(map, fast, sizeof(fast));
    CHECK_EQ(mouse_page()[kMouseHiX], 2);

    // Медленное движение не пропадает: датчик шлёт по единице, и при
    // скорости 1 четыре отчёта обязаны дать ровно один шаг, а не ноль.
    usb_map_set_mouse(MouseTuning{1, false});
    mouse_reset();
    const uint8_t slow[4] = {0x00, 1, 0, 0};
    for (int i = 0; i < 3; ++i)
        usb_map_mouse(map, slow, sizeof(slow));
    CHECK_EQ(mouse_page()[kMouseHiX], 0);
    usb_map_mouse(map, slow, sizeof(slow));
    CHECK_EQ(mouse_page()[kMouseHiX], 1);
    for (int i = 0; i < 4; ++i)
        usb_map_mouse(map, slow, sizeof(slow));
    CHECK_EQ(mouse_page()[kMouseHiX], 2);

    // Остаток одного знака с частным: движение туда-сюда не набирает сдвиг.
    usb_map_set_mouse(MouseTuning{2, false});
    mouse_reset();
    const uint8_t right1[4] = {0x00, 1, 0, 0};
    const uint8_t left1[4]  = {0x00, 0xff, 0, 0};
    for (int i = 0; i < 8; ++i) {
        usb_map_mouse(map, right1, sizeof(right1));
        usb_map_mouse(map, left1, sizeof(left1));
    }
    CHECK_EQ(mouse_page()[kMouseHiX], 0);

    // Кнопки местами: нажата левая, на матрице гаснет правая.
    usb_map_set_mouse(MouseTuning{4, true});
    mouse_reset();
    const uint8_t left[4] = {0x01, 0, 0, 0};
    usb_map_mouse(map, left, sizeof(left));
    CHECK_EQ(mouse_page()[kMouseHiButtons], static_cast<uint8_t>(0xff & ~kMouseButtonRight));

    // Средняя остаётся средней при любой перестановке.
    mouse_reset();
    const uint8_t middle[4] = {0x04, 0, 0, 0};
    usb_map_mouse(map, middle, sizeof(middle));
    CHECK_EQ(mouse_page()[kMouseHiButtons], static_cast<uint8_t>(0xff & ~kMouseButtonMiddle));

    usb_map_set_mouse(MouseTuning{});
}

// Обмен кнопок жестом: обе зажаты полсекунды. Движение в отчёте нулевое -
// проверяется ровно срок и ровно кнопки.
void mouse_autoswap_tests() {
    ReportMap map;
    map                   = kBootMouseMap;
    const uint8_t both[4] = {0x03, 0, 0, 0};
    const uint8_t none[4] = {0x00, 0, 0, 0};
    const uint8_t left[4] = {0x01, 0, 0, 0};

    // Умолчание - выключено: обе кнопки разом нажимают и в играх.
    CHECK(!MouseTuning{}.autoswap);

    MouseTuning t;
    t.autoswap = true;
    usb_map_set_mouse(t);
    mouse_reset();
    CHECK(!usb_map_mouse_swapped());

    // Коротко зажатые обе кнопки ничего не меняют: в играх так делают.
    usb_map_mouse(map, both, sizeof(both));
    g_test_time_us += 499999;
    usb_map_mouse(map, both, sizeof(both));
    CHECK(!usb_map_mouse_swapped());

    // Полсекунды - обмен, и ровно один раз, сколько бы отчётов ни пришло.
    g_test_time_us += 1;
    usb_map_mouse(map, both, sizeof(both));
    CHECK(usb_map_mouse_swapped());
    g_test_time_us += 2000000;
    usb_map_mouse(map, both, sizeof(both));
    CHECK(usb_map_mouse_swapped());

    // Обмен виден машине: нажата левая - гаснет правая.
    usb_map_mouse(map, none, sizeof(none));
    usb_map_mouse(map, left, sizeof(left));
    CHECK_EQ(mouse_page()[kMouseHiButtons], static_cast<uint8_t>(0xff & ~kMouseButtonRight));

    // Отпустили и зажали снова - обмен обратно.
    usb_map_mouse(map, none, sizeof(none));
    usb_map_mouse(map, both, sizeof(both));
    g_test_time_us += 500000;
    usb_map_mouse(map, both, sizeof(both));
    CHECK(!usb_map_mouse_swapped());

    // Срок считается заново от нажатия, а не от прошлого жеста: иначе
    // следующее касание обеих кнопок щёлкнуло бы сразу.
    usb_map_mouse(map, none, sizeof(none));
    g_test_time_us += 2000000;
    usb_map_mouse(map, both, sizeof(both));
    CHECK(!usb_map_mouse_swapped());

    // Неподвижная мышь: один отчёт с обеими кнопками и тишина (SET_IDLE 0).
    // Срок доходит витком USB, без второго отчёта.
    // Часы возвращаются: время журнала у тестов дальше прежнее.
    const auto idle_from = g_test_time_us;
    usb_map_mouse(map, none, sizeof(none));
    usb_map_mouse(map, both, sizeof(both));
    g_test_time_us += 600000;
    usb_map_mouse_tick();
    CHECK(usb_map_mouse_swapped());
    usb_map_mouse(map, none, sizeof(none));
    g_test_time_us = idle_from;

    // Пустой отчёт (ZLP) не отпускает кнопку: перетаскивание не рвётся.
    usb_map_mouse(map, left, sizeof(left));
    usb_map_mouse(map, left, 0);
    CHECK((mouse_page()[kMouseHiButtons] & (kMouseButtonLeft | kMouseButtonRight)) != (kMouseButtonLeft | kMouseButtonRight));
    usb_map_mouse(map, none, sizeof(none));

    // Запрет в настройках: жест не работает вовсе.
    t.autoswap = false;
    usb_map_set_mouse(t);
    usb_map_mouse(map, both, sizeof(both));
    g_test_time_us += 2000000;
    usb_map_mouse(map, both, sizeof(both));
    CHECK(!usb_map_mouse_swapped());

    usb_map_set_mouse(MouseTuning{});
}

// Дескриптор оборван посередине предмета (устройство ответило короче
// заявленного). Разбор - только по целым предметам: за обрывом в буфере
// лежит ось X, и карта её видеть не должна.
void mouse_cut_descriptor_tests() {
    static uint8_t buf[70000]; // за обрывом - нули: старый разбор шёл до 64 КБ
    const uint8_t head[] = {
        0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00, // Desktop, Mouse, Pointer
        0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, // кнопки 1..3
        0x95, 0x03, 0x75, 0x01, 0x81, 0x02,                         // Input 3 бита
        0x95,                                                       // оборван здесь
    };
    const uint8_t tail[] = {0x01, 0x05, 0x01, 0x09, 0x30, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0};
    std::memcpy(buf, head, sizeof(head));
    std::memcpy(buf + sizeof(head), tail, sizeof(tail));
    ReportMap map;
    const bool ok = report_map_build(buf, sizeof(head), map);
    std::printf("  cut descriptor: built %d, buttons %u, x %d\n", ok ? 1 : 0, map.button_count, map.field(Axis::X).present() ? 1 : 0);
    CHECK(ok);
    CHECK_EQ(map.button_count, 3u);
    CHECK(!map.field(Axis::X).present());
}

// Мышь за длинным предметом Consumer (17 назначений поштучно) и за
// десятью вложенными коллекциями: карта мыши полная, с колесом.
void mouse_parser_ceiling_tests() {
    uint8_t d[512];
    uint16_t n     = 0;
    const auto put = [&](std::initializer_list<uint8_t> b) {
        for (uint8_t v : b)
            d[n++] = v;
    };
    put({0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x02}); // Consumer, отчёт 2
    for (uint8_t i = 0; i < 17; ++i)
        put({0x09, static_cast<uint8_t>(0xb0 + i)});
    put({0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x11, 0x81, 0x02, 0x95, 0x07, 0x81, 0x01, 0xc0});
    for (uint8_t i = 0; i < 10; ++i)
        put({0x06, 0x00, 0xff, 0x09, 0x01, 0xa1, 0x01, 0xc0}); // вендорские коллекции
    put({0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x01, 0x09, 0x01, 0xa1, 0x00});
    put({0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x05, 0x81, 0x01});
    put({0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06, 0xc0, 0xc0});
    ReportMap map;
    const bool ok = report_map_build(d, n, map);
    std::printf("  mouse after a long consumer item and 10 collections: built %d, code %u, buttons %u, wheel %d\n", ok ? 1 : 0, report_map_last_error(),
                map.button_count, map.field(Axis::Wheel).present() ? 1 : 0);
    CHECK(ok);
    CHECK_EQ(map.button_count, 3u);
    CHECK(map.field(Axis::X).present() && map.field(Axis::Y).present() && map.field(Axis::Wheel).present());
}

// Мышь не первой верхней коллекцией. Consumer перед мышью: роль - мышь, и
// оси с кнопками - из её отчёта. Тачпад перед мышью: его поля карта не
// берёт. Клавиатура перед мышью остаётся клавиатурой.
void mouse_collection_choice_tests() {
    const uint8_t mouse_tail[] = {
        0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x02, 0x09, 0x01, 0xa1, 0x00, // Mouse, отчёт 2
        0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x05, 0x81,
        0x01, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x02, 0x81, 0x06, 0xc0, 0xc0,
    };
    const uint8_t consumer[] = {0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x01, 0x09, 0xe9, 0x15, 0x00, 0x25,
                                0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, 0x95, 0x07, 0x81, 0x01, 0xc0};
    const uint8_t touchpad[] = {
        0x05, 0x0d, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x01, // Digitizer Touch Pad, отчёт 1
        0x05, 0x09, 0x09, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, 0x95, 0x07, 0x81, 0x01,
        0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xff, 0x0f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02, 0xc0,
    };
    const uint8_t keyboard[] = {0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xe0, 0x29,
                                0xe7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0xc0};
    uint8_t d[256];
    const auto join = [&d](const uint8_t* a, size_t na, const uint8_t* b, size_t nb) {
        std::memcpy(d, a, na);
        std::memcpy(d + na, b, nb);
        return static_cast<uint16_t>(na + nb);
    };
    uint16_t page = 0, usage = 0;

    uint16_t n = join(consumer, sizeof(consumer), mouse_tail, sizeof(mouse_tail));
    CHECK(report_top_usage(d, n, page, usage));
    CHECK(hid_role_of(0, true, page, usage) == HidRole::Mouse);

    n = join(touchpad, sizeof(touchpad), mouse_tail, sizeof(mouse_tail));
    ReportMap map;
    CHECK(report_map_build(d, n, map));
    CHECK_EQ(map.button_count, 3u);
    MouseTuning tune;
    usb_map_set_mouse(tune);
    mouse_reset();
    const uint8_t touch[] = {0x01, 0x01, 0x00, 0x08, 0x00, 0x08};
    usb_map_mouse(map, touch, sizeof(touch)); // отчёт тачпада - не мышь
    const uint8_t move[] = {0x02, 0x01, 0x05, 0xfb};
    usb_map_mouse(map, move, sizeof(move));
    std::printf("  touchpad before the mouse: x %u, y %u, buttons %02X\n", mouse_page()[kMouseHiX], mouse_page()[kMouseHiY], mouse_page()[kMouseHiButtons]);
    CHECK_EQ(mouse_page()[kMouseHiX], 5u);
    CHECK((mouse_page()[kMouseHiButtons] & kMouseButtonLeft) == 0);
    const uint8_t up[] = {0x02, 0x00, 0x00, 0x00};
    usb_map_mouse(map, up, sizeof(up));

    n = join(keyboard, sizeof(keyboard), mouse_tail, sizeof(mouse_tail));
    CHECK(report_top_usage(d, n, page, usage));
    CHECK(hid_role_of(0, true, page, usage) == HidRole::Keyboard);
    // Карта такого интерфейса несёт и клавиатуру, и мышь: плата читает обе.
    ReportMap both;
    CHECK(report_map_build(d, n, both));
    CHECK(both.keyboard.modifier_count == 8 && both.field(Axis::X).present() && both.button_count == 3);
}

// Две мыши: отчёт второй не отпускает кнопку первой. Переподключение не
// сбрасывает счётчики: программа не видит скачка курсора.
void mouse_two_sources_tests() {
    usb_map_set_mouse(MouseTuning{});
    mouse_reset();
    const uint8_t left[4] = {0x01, 0, 0, 0};
    const uint8_t idle[4] = {0x00, 0, 0, 0};
    usb_map_mouse(kBootMouseMap, left, sizeof(left), 0);
    usb_map_mouse(kBootMouseMap, idle, sizeof(idle), 1);
    CHECK((mouse_page()[kMouseHiButtons] & kMouseButtonLeft) == 0);
    usb_map_mouse(kBootMouseMap, idle, sizeof(idle), 0);
    CHECK((mouse_page()[kMouseHiButtons] & kMouseButtonLeft) != 0);

    mouse_attach();
    const uint8_t right10[4] = {0x00, 10, 0, 0};
    usb_map_mouse(kBootMouseMap, right10, sizeof(right10), 0);
    const uint8_t x = mouse_page()[kMouseHiX];
    mouse_detach();
    mouse_attach();
    std::printf("  reattached mouse keeps x %u (was %u)\n", mouse_page()[kMouseHiX], x);
    CHECK_EQ(mouse_page()[kMouseHiX], x);
    CHECK(x != 0);
    mouse_detach();
    usb_map_set_mouse(MouseTuning{}); // запас скорости - с нуля для тестов дальше
    mouse_reset();
}

void mouse_report_id_tests() {
    ReportMap map;
    CHECK(report_map_build(kMouseWithId, sizeof(kMouseWithId), map));
    CHECK(map.uses_report_ids);
    CHECK_EQ(static_cast<int>(map.button_count), 3);

    const Field& x = map.axis[static_cast<uint8_t>(Axis::X)];
    const Field& y = map.axis[static_cast<uint8_t>(Axis::Y)];
    CHECK(x.present() && y.present());
    // Смещения считаются от данных, номер отчёта в них не входит.
    CHECK_EQ(static_cast<int>(x.bit_offset), 8);
    CHECK_EQ(static_cast<int>(y.bit_offset), 16);
    CHECK_EQ(static_cast<int>(x.report_id), 1);
    CHECK_EQ(static_cast<int>(x.logical_min), -127); // знак расширен
    CHECK_EQ(static_cast<int>(x.logical_max), 127);

    mouse_reset();
    // Настоящий отчёт: номер 1, нажата вторая кнопка, X = +5, Y = -3.
    const uint8_t r[6] = {0x01, 0x02, 0x05, 0xfd, 0x00, 0x00};
    usb_map_mouse(map, r, sizeof(r));
    CHECK_EQ(mouse_page()[kMouseHiX], 5);
    CHECK_EQ(mouse_page()[kMouseHiY], 3); // -(-3) = +3
    CHECK_EQ(mouse_page()[kMouseHiButtons], static_cast<uint8_t>(0xff & ~kMouseButtonRight));

    // Отчёт с ЧУЖИМ номером не должен трогать состояние вовсе - именно на
    // этом ломалась мышь на плате.
    const uint8_t alien[6] = {0x02, 0x7f, 0x7f, 0x7f, 0x00, 0x00};
    usb_map_mouse(map, alien, sizeof(alien));
    CHECK_EQ(mouse_page()[kMouseHiX], 5);
    CHECK_EQ(mouse_page()[kMouseHiY], 3);
    CHECK_EQ(mouse_page()[kMouseHiButtons], static_cast<uint8_t>(0xff & ~kMouseButtonRight));
}

// clang-format off

// Мышь с осями по 16 разрядов без номеров отчёта (многие игровые). Хост
// переводит её в загрузочный протокол, и принявшая шлёт короткий отчёт.
const uint8_t kMouse16[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01,
    0x95, 0x03, 0x75, 0x01, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x05, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31,
    0x16, 0x01, 0x80, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06,
    0xc0, 0xc0
};

// Пульт, у которого назначений кнопок четыре, а разрядов восемь: хвост -
// поля Data со страницей Button без назначения. В покое они единицы.
const uint8_t kPadButtonTail[] = {
    0x05, 0x01, 0x09, 0x04, 0xa1, 0x01,
    0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x04, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0xc0
};
// clang-format on

void boot_protocol_tests() {
    // Длина по дескриптору: номер, байт кнопок, X, Y. Загрузочный отчёт
    // короче - по нему хост и выбирает загрузочную раскладку.
    ReportMap with_id;
    CHECK(report_map_build(kMouseWithId, sizeof(kMouseWithId), with_id));
    CHECK_EQ(static_cast<int>(report_map_bytes(with_id)), 4);
    ReportMap wide;
    CHECK(report_map_build(kMouse16, sizeof(kMouse16), wide));
    CHECK_EQ(static_cast<int>(report_map_bytes(wide)), 5);

    // Загрузочная раскладка: кнопки, dx, dy, колесо.
    const ReportMap& boot = kBootMouseMap;
    mouse_reset();
    const uint8_t r[4] = {0x01, 0x05, 0xfe, 0x00};
    usb_map_mouse(boot, r, sizeof(r));
    CHECK_EQ(mouse_page()[kMouseHiX], 5);
    CHECK_EQ(mouse_page()[kMouseHiY], 2);
    CHECK_EQ(mouse_page()[kMouseHiButtons], static_cast<uint8_t>(0xff & ~kMouseButtonLeft));

    // Короткий отчёт под картой дескриптора: оси не читаются, а кнопки
    // обязаны дойти - "отчёт мой" решает номер, а не прочитанная ось.
    mouse_reset();
    const uint8_t only_buttons[1] = {0x02};
    usb_map_mouse(wide, only_buttons, sizeof(only_buttons));
    CHECK_EQ(mouse_page()[kMouseHiButtons], static_cast<uint8_t>(0xff & ~kMouseButtonRight));

    // Верхняя коллекция: по ней берётся роль интерфейса без протокола.
    uint16_t page  = 0;
    uint16_t usage = 0;
    CHECK(report_top_usage(kMouseWithId, sizeof(kMouseWithId), page, usage));
    CHECK_EQ(static_cast<int>(page), 1);
    CHECK_EQ(static_cast<int>(usage), 2);
    CHECK(report_top_usage(kGamepad, sizeof(kGamepad), page, usage));
    CHECK_EQ(static_cast<int>(usage), 5);
    CHECK(report_top_usage(kPadButtonTail, sizeof(kPadButtonTail), page, usage));
    CHECK_EQ(static_cast<int>(usage), 4);

    // Роль интерфейса: протокол главнее коллекции; без протокола - по
    // коллекции; коллекции нет - геймпад; чужая страница - не берётся.
    CHECK(hid_role_of(1, false, 0, 0) == HidRole::Keyboard);
    CHECK(hid_role_of(2, true, 1, 5) == HidRole::Mouse);
    CHECK(hid_role_of(0, true, 1, 2) == HidRole::Mouse);
    CHECK(hid_role_of(0, true, 1, 6) == HidRole::Keyboard);
    CHECK(hid_role_of(0, true, 1, 4) == HidRole::Gamepad);
    CHECK(hid_role_of(0, true, 1, 5) == HidRole::Gamepad);
    CHECK(hid_role_of(0, false, 0, 0) == HidRole::Gamepad);
    CHECK(hid_role_of(0, true, 0x0c, 1) == HidRole::None);
    CHECK(hid_role_of(0, true, 1, 0x80) == HidRole::None);
    CHECK(hid_role_of(3, true, 0x0c, 1) == HidRole::Gamepad);

    // Хвост кнопок без назначения не кнопки: иначе FIRE зажат в покое.
    ReportMap pad;
    CHECK(report_map_build(kPadButtonTail, sizeof(kPadButtonTail), pad));
    CHECK_EQ(static_cast<int>(pad.button_count), 4);
    joystick_reset();
    const uint8_t idle[3] = {0x80, 0x80, 0xf0};
    pad_gamepad(0, pad, idle, sizeof(idle));
    CHECK_EQ(joystick_state(), 0);
}

void gamepad_tests() {
    ReportMap map;
    CHECK(report_map_build(kGamepad, sizeof(kGamepad), map));
    CHECK(!map.uses_report_ids);
    CHECK_EQ(static_cast<int>(map.button_count), 8);

    const Field& x = map.axis[static_cast<uint8_t>(Axis::X)];
    const Field& y = map.axis[static_cast<uint8_t>(Axis::Y)];
    CHECK_EQ(static_cast<int>(x.bit_offset), 0);
    CHECK_EQ(static_cast<int>(y.bit_offset), 8);
    CHECK_EQ(static_cast<int>(x.logical_max), 255);
    CHECK(map.hat.present());
    CHECK_EQ(static_cast<int>(map.hat.bit_offset), 16);
    CHECK_EQ(static_cast<int>(map.hat.bit_size), 4);
    // Кнопки идут за шляпкой и её добивкой.
    CHECK_EQ(static_cast<int>(map.button[0].bit_offset), 24);
    CHECK_EQ(static_cast<int>(map.button[7].bit_offset), 31);

    joystick_reset();
    // Середина осей и шляпка в покое (8 вне диапазона 0..7).
    const uint8_t centre[4] = {0x80, 0x80, 0x08, 0x00};
    pad_gamepad(0, map, centre, sizeof(centre));
    CHECK_EQ(joystick_state(), 0);

    // Влево и вверх: обе оси в нуле.
    const uint8_t up_left[4] = {0x00, 0x00, 0x08, 0x00};
    pad_gamepad(0, map, up_left, sizeof(up_left));
    CHECK_EQ(joystick_state(), static_cast<uint8_t>(kJoyLeft | kJoyUp));

    // Вниз и огонь первой кнопкой.
    const uint8_t fire[4] = {0x80, 0xff, 0x08, 0x01};
    pad_gamepad(0, map, fire, sizeof(fire));
    CHECK_EQ(joystick_state(), static_cast<uint8_t>(kJoyDown | kJoyFire));

    // Мёртвая зона - восьмая доля диапазона, то есть +-31 от середины.
    const uint8_t drift[4] = {0x90, 0x70, 0x08, 0x00};
    pad_gamepad(0, map, drift, sizeof(drift));
    CHECK_EQ(joystick_state(), 0);

    // Шляпка: 0 вверх, 2 вправо, 3 вниз-вправо.
    const uint8_t hat_up[4] = {0x80, 0x80, 0x00, 0x00};
    pad_gamepad(0, map, hat_up, sizeof(hat_up));
    CHECK_EQ(joystick_state(), kJoyUp);
    const uint8_t hat_right[4] = {0x80, 0x80, 0x02, 0x00};
    pad_gamepad(0, map, hat_right, sizeof(hat_right));
    CHECK_EQ(joystick_state(), kJoyRight);
    const uint8_t hat_dr[4] = {0x80, 0x80, 0x03, 0x00};
    pad_gamepad(0, map, hat_dr, sizeof(hat_dr));
    CHECK_EQ(joystick_state(), static_cast<uint8_t>(kJoyDown | kJoyRight));

    // Кнопка восьмая по умолчанию пуста, первая - огонь.
    const uint8_t b8[4] = {0x80, 0x80, 0x08, 0x80};
    pad_gamepad(0, map, b8, sizeof(b8));
    CHECK_EQ(joystick_state(), 0);
    const uint8_t b1[4] = {0x80, 0x80, 0x08, 0x01};
    pad_gamepad(0, map, b1, sizeof(b1));
    CHECK_EQ(joystick_state(), kJoyFire);

    pad_gamepad_release_all();
    CHECK_EQ(joystick_state(), 0);
}

// Системная кнопка - восьмая: сама молчит, с первой - NMI, со второй -
// профиль 2. Зажатое при подключении фронтом не считается; кнопка,
// нажатая при системной, молчит до отпускания.
void gamepad_system_tests() {
    ReportMap map;
    CHECK(report_map_build(kGamepad, sizeof(kGamepad), map));
    const PadProfile profiles[kPadProfiles] = {kDefaultPadProfile, kDefaultPadProfile, kDefaultPadProfile};
    PadSystem sys{};
    sys.button                                           = 8;
    sys.combo[static_cast<uint8_t>(PadAction::Nmi)]      = 1;
    sys.combo[static_cast<uint8_t>(PadAction::Profile2)] = 2;
    pad_slot_give(0);
    pad_slot_bind(0, &profiles, &sys);
    const int nmi0   = s_nmi_requests;
    const auto press = [&map](uint8_t buttons) {
        const uint8_t r[4] = {0x80, 0x80, 0x08, buttons};
        pad_gamepad(0, map, r, sizeof(r));
        return joystick_state();
    };
    CHECK_EQ(press(0x81), 0); // зажато при подключении
    CHECK_EQ(s_nmi_requests - nmi0, 0);
    CHECK_EQ(press(0x00), 0);
    CHECK_EQ(press(0x80), 0);
    CHECK_EQ(press(0x81), 0);
    CHECK_EQ(s_nmi_requests - nmi0, 1);
    CHECK_EQ(press(0x81), 0); // держится - не повторяется
    CHECK_EQ(s_nmi_requests - nmi0, 1);
    CHECK_EQ(press(0x01), 0); // системную отпустили, первая молчит
    CHECK_EQ(press(0x00), 0);
    CHECK_EQ(press(0x01), kJoyFire);
    CHECK_EQ(press(0x80), 0);
    CHECK_EQ(press(0x82), 0);
    CHECK_EQ(static_cast<int>(pad_slot_selected(0)), 1);
    CHECK_EQ(s_nmi_requests - nmi0, 1);
    pad_slot_give(0);
}

// Модификатор - кнопка 7, сама молчит. Кнопка 1, нажатая при нём, берёт
// FIRE2 из слоя до отпускания; без него - FIRE профиля. У кнопки 3 в слое
// пусто - её FIRE3 и при модификаторе.
void gamepad_modifier_tests() {
    ReportMap map;
    CHECK(report_map_build(kGamepad, sizeof(kGamepad), map));
    const PadProfile profiles[kPadProfiles] = {kDefaultPadProfile, kDefaultPadProfile, kDefaultPadProfile};
    static PadModifier mod;
    mod                 = PadModifier{};
    mod.button          = 7;
    mod.target[0][0][0] = target_joy(5);
    pad_slot_give(0);
    pad_slot_bind(0, &profiles, nullptr, &mod);
    const auto press = [&map](uint8_t buttons) {
        const uint8_t r[4] = {0x80, 0x80, 0x08, buttons};
        pad_gamepad(0, map, r, sizeof(r));
        return joystick_state();
    };
    CHECK_EQ(press(0x00), 0);
    CHECK_EQ(press(0x40), 0);
    CHECK_EQ(press(0x41), kJoyFire2);
    CHECK_EQ(press(0x01), kJoyFire2);
    CHECK_EQ(press(0x00), 0);
    CHECK_EQ(press(0x01), kJoyFire);
    CHECK_EQ(press(0x41), kJoyFire); // нажата до модификатора - профиль
    CHECK_EQ(press(0x40), 0);
    CHECK_EQ(press(0x44), 0x40); // FIRE3
    // Редактор открыт: пульт машине ничего не нажимает - и зажатое до
    // открытия отпущено сразу, без нового отчёта.
    CHECK_EQ(joystick_state(), 0x40); // FIRE3 от прошлого отчёта
    pad_gamepad_mute(true);
    CHECK_EQ(joystick_state(), 0);
    CHECK_EQ(press(0x01), 0);
    pad_gamepad_mute(false);
    CHECK_EQ(press(0x01), kJoyFire);
    // Слой выбранного профиля: в профиле 2 у кнопки 1 - FIRE3.
    mod.target[1][0][0] = target_joy(6);
    pad_slot_select(0, 1);
    CHECK_EQ(press(0x00), 0);
    CHECK_EQ(press(0x40), 0);
    CHECK_EQ(press(0x41), 0x40);
    pad_slot_select(0, 0);
    CHECK_EQ(press(0x40), 0);
    CHECK_EQ(press(0x41), kJoyFire2);
    pad_slot_give(0);
    // Слой пуст только при обеих пустых целях: {нет, клавиша} - клавиша.
    uint8_t shift[kPadControls][kPadTargets] = {};
    shift[0][1]                              = target_key(0, 1);
    CHECK_EQ(pad_apply(kDefaultPadProfile, 1, nullptr, shift, 1).rows[0], 2);
}

// Мышь от пульта: стик вправо до упора - 200 точек в секунду, на четверть
// хода - меньше; кнопка 1 - левая кнопка мыши; кнопка 2 - колесо: щелчок
// сразу, через 0.4 с - 10 в секунду. Ход считается витками по 2 мс, без
// новых отчётов.
void gamepad_mouse_tests() {
    ReportMap map;
    CHECK(report_map_build(kGamepad, sizeof(kGamepad), map));
    PadProfile p                                 = kDefaultPadProfile;
    p.target[pad_axis_control(Axis::X, true)][0] = target_mouse(PadMouse::Right);
    p.target[0][0]                               = target_mouse(PadMouse::ButtonL);
    p.target[1][0]                               = target_mouse(PadMouse::WheelUp);
    const PadProfile profiles[kPadProfiles]      = {p, p, p};
    pad_slot_give(0);
    pad_slot_bind(0, &profiles);
    mouse_reset();
    const uint8_t* page = mouse_page();
    uint32_t now        = 1000000;
    const auto run      = [&now](uint32_t ms) {
        for (uint32_t i = 0; i < ms / 2; ++i) {
            now += 2000;
            pad_gamepad_tick(now);
        }
    };
    const auto report = [&map](uint8_t x, uint8_t buttons) {
        const uint8_t r[4] = {x, 0x80, 0x08, buttons};
        pad_gamepad(0, map, r, sizeof(r));
    };
    pad_gamepad_tick(now);
    report(0xff, 0);
    run(500);
    CHECK_EQ(static_cast<int>(page[kMouseHiX]), 100);
    report(0xc0, 0); // за мёртвой зоной на 34 из 96: скорость 70
    run(500);
    CHECK_EQ(static_cast<int>(page[kMouseHiX]), 135);
    report(0x80, 0x01);
    CHECK_EQ(page[kMouseHiButtons] & kMouseButtonLeft, 0);
    const int wheel0 = page[kMouseHiButtons] >> 4; // счётчик четырёхразрядный
    report(0x80, 0x02);
    CHECK_EQ(page[kMouseHiButtons] & kMouseButtonLeft, kMouseButtonLeft);
    run(2);
    CHECK_EQ(((page[kMouseHiButtons] >> 4) - wheel0) & 0xf, 1);
    run(398);
    CHECK_EQ(((page[kMouseHiButtons] >> 4) - wheel0) & 0xf, 1);
    run(600); // пауза кончается в первом витке: за 598 мс - 5 щелчков
    CHECK_EQ(((page[kMouseHiButtons] >> 4) - wheel0) & 0xf, 6);
    report(0x80, 0);
    run(500);
    CHECK_EQ(static_cast<int>(page[kMouseHiX]), 135);
    CHECK_EQ(((page[kMouseHiButtons] >> 4) - wheel0) & 0xf, 6);
    pad_slot_give(0);
}

// Клавиатура с номером отчёта: модификаторы разрядами, коды массивом из
// шести слотов. Загрузочная раскладка к такому отчёту неприменима -
// первый байт номер, а не модификаторы.
// clang-format off
const uint8_t kKeyboardWithId[] = {
    0x05, 0x01,       // Usage Page (Generic Desktop)
    0x09, 0x06,       // Usage (Keyboard)
    0xa1, 0x01,       // Collection (Application)
    0x85, 0x02,       //   Report ID (2)
    0x05, 0x07,       //   Usage Page (Keyboard)
    0x19, 0xe0, 0x29, 0xe7,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08,
    0x81, 0x02,       //   Input - восемь модификаторов по разряду
    0x95, 0x01, 0x75, 0x08,
    0x81, 0x01,       //   Input (Constant) - байт запаса
    0x95, 0x06, 0x75, 0x08,
    0x15, 0x00, 0x25, 0x65,
    0x05, 0x07,
    0x19, 0x00, 0x29, 0x65,
    0x81, 0x00,       //   Input (Data, Array) - шесть слотов кодов
    0xc0
};
// clang-format on

void keyboard_descriptor_tests() {
    ReportMap map;
    CHECK(report_map_build(kKeyboardWithId, sizeof(kKeyboardWithId), map));
    CHECK(map.uses_report_ids);

    const KeyboardMap& k = map.keyboard;
    CHECK(k.present());
    CHECK_EQ(static_cast<int>(k.report_id), 2);
    CHECK_EQ(static_cast<int>(k.modifier_count), 8);
    // Модификаторы идут разрядами 0..7 с назначениями 0xE0..0xE7.
    CHECK_EQ(static_cast<int>(k.modifier[0].bit_offset), 0);
    CHECK_EQ(static_cast<int>(k.modifier_usage[0]), 0xe0);
    CHECK_EQ(static_cast<int>(k.modifier_usage[1]), 0xe1);
    CHECK_EQ(static_cast<int>(k.modifier_usage[7]), 0xe7);
    // Массив: шесть слотов по байту, за модификаторами и байтом запаса.
    CHECK_EQ(static_cast<int>(k.slot_count), 6);
    CHECK_EQ(static_cast<int>(k.slot_bit_size), 8);
    CHECK_EQ(static_cast<int>(k.slot_bit_offset), 16);

    // Левый Shift и клавиша A. Номер отчёта 2 первым байтом.
    keyboard_reset();
    const uint8_t r[8] = {0x02, 0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00};
    usb_map_keyboard(map, r, sizeof(r));
    CHECK_EQ(keyboard_page()[0xfe], 0xfe); // CAPS SHIFT в полустроке A8
    CHECK_EQ(keyboard_page()[0xfd], 0xfe); // A в полустроке A9

    // Отчёт с чужим номером состояние не трогает.
    const uint8_t alien[8] = {0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    usb_map_keyboard(map, alien, sizeof(alien));
    CHECK_EQ(keyboard_page()[0xfe], 0xfe);
    CHECK_EQ(keyboard_page()[0xfd], 0xfe);

    // Отпускание: тот же отчёт без кодов и модификаторов.
    const uint8_t up[8] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    usb_map_keyboard(map, up, sizeof(up));
    CHECK_EQ(keyboard_page()[0x00], 0xff);

    // Больше клавиш, чем отдаёт массив: признак переполнения, состояние
    // прежнее.
    const uint8_t rollover[8] = {0x02, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01};
    usb_map_keyboard(map, rollover, sizeof(rollover));
    CHECK_EQ(keyboard_page()[0x00], 0xff);
}

// Загрузочный отчёт короче восьми байт отвергается целиком: матрица и
// сигналы прежние, даже если коды в нём прочитать можно.
void keyboard_boot_short_tests() {
    keyboard_reset();
    usb_map_keyboard_release_all();
    kbd_report(0);
    const ReportMap none;

    kbd_report(0, 0x04); // A
    CHECK_EQ(kbd_read(0xfd), 0xfe);
    // Семь байт без клавиш: отпускания нет.
    const uint8_t up7[7] = {0, 0, 0, 0, 0, 0, 0};
    usb_map_keyboard(none, up7, sizeof(up7));
    CHECK_EQ(kbd_read(0xfd), 0xfe);
    kbd_report(0);

    // Три байта с кодом B: нажатия нет.
    const uint8_t b3[3] = {0, 0, 0x05};
    usb_map_keyboard(none, b3, sizeof(b3));
    CHECK_EQ(kbd_read(0x7f), 0xff);

    // F11 в коротком отчёте сигнала не подаёт.
    const int nmi0       = s_nmi_requests;
    const uint8_t f11[7] = {0, 0, 0x44, 0, 0, 0, 0};
    usb_map_keyboard(none, f11, sizeof(f11));
    CHECK_EQ(s_nmi_requests - nmi0, 0);
    kbd_report(0, 0x44);
    CHECK_EQ(s_nmi_requests - nmi0, 1);
    kbd_report(0);

    // Отчёт с номером под картой дескриптора разбирается и короче восьми
    // байт: правило длины - только у загрузочной раскладки.
    ReportMap map;
    CHECK(report_map_build(kKeyboardWithId, sizeof(kKeyboardWithId), map));
    const uint8_t r4[4] = {0x02, 0x00, 0x00, 0x05}; // номер, модификаторы, запас, B
    usb_map_keyboard(map, r4, sizeof(r4));
    CHECK_EQ(kbd_read(0x7f), 0xef);
    kbd_report(0);
}

// Разбор по дескриптору и загрузочная раскладка дают одну матрицу: тот же
// отчёт, с номером и без, при любом байте модификаторов.
void keyboard_map_matches_boot_tests() {
    ReportMap map;
    CHECK(report_map_build(kKeyboardWithId, sizeof(kKeyboardWithId), map));
    const uint8_t codes[] = {0x04, 0x1e, 0x2d, 0x38, 0x4c, 0x50, 0x28, 0x3a};
    uint32_t differ       = 0;
    for (const uint8_t code : codes) {
        for (uint32_t mods = 0; mods < 256; ++mods) {
            usb_map_keyboard_release_all();
            const uint8_t boot[8] = {static_cast<uint8_t>(mods), 0, code, 0x05, 0, 0, 0, 0};
            const ReportMap none;
            usb_map_keyboard(none, boot, sizeof(boot));
            uint8_t want[256];
            std::memcpy(want, keyboard_page(), sizeof(want));
            usb_map_keyboard_release_all();
            const uint8_t with_id[9] = {0x02, static_cast<uint8_t>(mods), 0, code, 0x05, 0, 0, 0, 0};
            usb_map_keyboard(map, with_id, sizeof(with_id));
            if (std::memcmp(want, keyboard_page(), sizeof(want)) != 0) ++differ;
        }
    }
    CHECK_EQ(differ, 0u);
    usb_map_keyboard_release_all();
    usb_map_set_key_mode(KeyMode::Normal);
}

// Левый Shift выбирает верхний знак клавиши, остальные модификаторы
// нажимают то, что им назначено настройкой.
void modifier_role_tests() {
    keyboard_reset();

    // Shift+2 - это "@", то есть SYMBOL SHIFT и 2. CAPS SHIFT при этом не
    // нажат: знак уже набран, добавлять к нему регистр нечего.
    kbd_report(0x02, 0x1f);
    CHECK_EQ(kbd_read(0x7f), 0xfd); // SYMBOL SHIFT
    CHECK_EQ(kbd_read(0xf7), 0xfd); // 2
    CHECK_EQ(kbd_read(0xfe), 0xff); // CAPS SHIFT свободен

    // У буквы верхней записи нет, и тот же Shift становится CAPS SHIFT.
    kbd_report(0x02, 0x04);
    CHECK_EQ(kbd_read(0xfe), 0xfe); // CAPS SHIFT
    CHECK_EQ(kbd_read(0xfd), 0xfe); // A
    CHECK_EQ(kbd_read(0x7f), 0xff); // SYMBOL SHIFT свободен

    // Правый Shift по умолчанию просто CAPS SHIFT: верхний знак он не
    // выбирает, поэтому выходит цифра, а не "@".
    kbd_report(0x20, 0x1f);
    CHECK_EQ(kbd_read(0xfe), 0xfe); // CAPS SHIFT
    CHECK_EQ(kbd_read(0xf7), 0xfd); // 2
    CHECK_EQ(kbd_read(0x7f), 0xff); // SYMBOL SHIFT свободен

    // Alt по умолчанию машине не отдан вовсе.
    kbd_report(0x04, 0x1f);
    CHECK_EQ(kbd_read(0xfe), 0xff);
    CHECK_EQ(kbd_read(0x7f), 0xff);
    CHECK_EQ(kbd_read(0xf7), 0xfd);

    // Настройка меняет роль, раскладка при этом та же.
    ModifierRoles roles = ModifierRoles{};
    roles.right_shift   = ModRole::SymbolShift;
    roles.left_alt      = ModRole::CapsShift;
    usb_map_set_modifiers(roles);
    CHECK_EQ(static_cast<int>(usb_map_modifiers().right_shift), static_cast<int>(ModRole::SymbolShift));

    kbd_report(0x20, 0x1f);
    CHECK_EQ(kbd_read(0x7f), 0xfd); // SYMBOL SHIFT
    CHECK_EQ(kbd_read(0xfe), 0xff); // CAPS SHIFT свободен

    kbd_report(0x04);
    CHECK_EQ(kbd_read(0xfe), 0xfe); // CAPS SHIFT

    usb_map_set_modifiers(ModifierRoles{});
    kbd_report(0);
    CHECK_EQ(kbd_read(0xfe), 0xff);
}

// Быстрый режим управления: Win+F1 обычный, Win+F2 - стрелки, Enter и
// пробел уходят в Kempston, а не в матрицу.
void key_mode_tests() {
    keyboard_reset();
    joystick_reset();
    usb_map_keyboard_release_all();
    usb_map_set_key_mode(KeyMode::Normal);
    kbd_report(0); // взвести сигналы: после подключения нужен отпуск

    // Обычный режим: стрелка вверх - это CAPS SHIFT и "7".
    kbd_report(0, 0x52);
    CHECK_EQ(kbd_read(0xfe), 0xfe); // CAPS SHIFT
    CHECK_EQ(kbd_read(0xef), 0xf7); // "7"
    CHECK_EQ(joystick_state(), 0);
    kbd_report(0);

    // Win+F5 - второй профиль первого пульта, Win+F9 - третий второго.
    kbd_report(0x08, 0x3e);
    kbd_report(0);
    kbd_report(0x08, 0x42);
    kbd_report(0);
    CHECK_EQ(static_cast<int>(pad_slot_selected(0)), 1);
    CHECK_EQ(static_cast<int>(pad_slot_selected(1)), 2);
    pad_slot_select(0, 0);
    pad_slot_select(1, 0);

    // Win+F2 - переключились.
    kbd_report(0x08, 0x3b);
    CHECK(usb_map_key_mode() == KeyMode::KempstonArrows);
    kbd_report(0);

    // Теперь стрелка вверх - только джойстик, в матрице тихо.
    kbd_report(0, 0x52);
    CHECK_EQ(joystick_state(), kJoyUp);
    CHECK_EQ(kbd_read(0xfe), 0xff);
    CHECK_EQ(kbd_read(0xef), 0xff);

    // Enter и пробел - огонь, и тоже мимо матрицы. Вместе со стрелкой:
    // направление и огонь разом игры и ждут.
    kbd_report(0, 0x50, 0x28);
    CHECK_EQ(joystick_state(), static_cast<uint8_t>(kJoyLeft | kJoyFire));
    CHECK_EQ(kbd_read(0xbf), 0xff); // ENTER
    kbd_report(0, 0x2c);
    CHECK_EQ(joystick_state(), kJoyFire);
    CHECK_EQ(kbd_read(0x7f), 0xff); // пробел

    // Прочие клавиши в этом режиме работают как всегда.
    kbd_report(0, 0x04); // "A"
    CHECK_EQ(kbd_read(0xfd), 0xfe);
    CHECK_EQ(joystick_state(), 0);

    // NMI (F11), как и сброс, возвращает обычный режим: после него машина
    // ждёт обычную клавиатуру.
    const int nmi0 = s_nmi_requests;
    kbd_report(0);
    kbd_report(0, 0x44); // F11
    CHECK_EQ(s_nmi_requests - nmi0, 1);
    CHECK(usb_map_key_mode() == KeyMode::Normal);
    kbd_report(0);

    // Снова Win+F2, затем Win+F1 - обратно, и стрелка снова клавиша.
    kbd_report(0x08, 0x3b);
    CHECK(usb_map_key_mode() == KeyMode::KempstonArrows);
    kbd_report(0);
    kbd_report(0x08, 0x3a);
    CHECK(usb_map_key_mode() == KeyMode::Normal);
    kbd_report(0);
    kbd_report(0, 0x52);
    CHECK_EQ(kbd_read(0xfe), 0xfe);
    CHECK_EQ(joystick_state(), 0);
    kbd_report(0);

    // Одиночные F1 и F2 режим не трогают: без Win это обычные клавиши,
    // которых в матрице нет.
    kbd_report(0, 0x3b);
    CHECK(usb_map_key_mode() == KeyMode::Normal);
    kbd_report(0);

    // Геймпад и клавиатура складываются, а не гасят друг друга.
    usb_map_set_key_mode(KeyMode::KempstonArrows);
    joystick_set_pad(0, kJoyFire);
    kbd_report(0, 0x4f); // стрелка вправо
    CHECK_EQ(joystick_state(), static_cast<uint8_t>(kJoyRight | kJoyFire));
    kbd_report(0);
    CHECK_EQ(joystick_state(), kJoyFire); // отпустили стрелку - огонь остался
    joystick_set_pad(0, 0);

    // Устройство выдернули - зажатое направление не висит.
    kbd_report(0, 0x51);
    CHECK_EQ(joystick_state(), kJoyDown);
    usb_map_keyboard_release_all();
    CHECK_EQ(joystick_state(), 0);

    // Своя привязка: Q вверх вторым к стрелке, Z на второй огонь. Q
    // уходит из матрицы, а стрелка вверх остаётся джойстиком.
    uint8_t keys[kJoyKeyActions][kJoyKeySlots] = {
        {0x4f, 0}, {0x50, 0}, {0x51, 0}, {0x52, 0x14}, {0x2c, 0}, {0x1d, 0}, {0, 0}, {0, 0},
    };
    usb_map_set_joy_keys(keys);
    kbd_report(0, 0x14); // Q
    CHECK_EQ(joystick_state(), kJoyUp);
    CHECK_EQ(kbd_read(0xfb), 0xff);
    kbd_report(0, 0x28); // Enter больше не огонь - он клавиша
    CHECK_EQ(joystick_state(), 0);
    CHECK_EQ(kbd_read(0xbf), 0xfe);
    // Пятиразрядный Kempston второй огонь не отдаёт, восьмиразрядный -
    // разрядом 5.
    kbd_report(0, 0x1d); // Z
    CHECK_EQ(joystick_state(), 0);
    joystick_set_wide(true);
    CHECK_EQ(joystick_state(), kJoyFire2);
    joystick_set_wide(false);
    CHECK_EQ(joystick_state(), 0);
    kbd_report(0);
    const uint8_t defaults[kJoyKeyActions][kJoyKeySlots] = {
        {0x4f, 0}, {0x50, 0}, {0x51, 0}, {0x52, 0}, {0x2c, 0x28}, {0, 0}, {0, 0}, {0, 0},
    };
    usb_map_set_joy_keys(defaults);

    usb_map_set_key_mode(KeyMode::Normal);
    joystick_reset();
}

// Захват клавиши для привязки: клавиша, которой взводили, не ловится;
// ловится первая после отпускания всех.
void key_capture_tests() {
    keyboard_reset();
    usb_map_keyboard_release_all();
    kbd_report(0);
    uint8_t code = 0;

    kbd_report(0, 0x28); // Enter зажат при взводе
    usb_map_capture_arm();
    kbd_report(0, 0x28);
    CHECK(!usb_map_capture_take(code));
    kbd_report(0, 0x28, 0x14); // к Enter добавили Q - всё ещё не отпускали
    CHECK(!usb_map_capture_take(code));
    kbd_report(0);
    CHECK(!usb_map_capture_take(code));
    kbd_report(0, 0x14);
    CHECK(usb_map_capture_take(code));
    CHECK_EQ(code, 0x14);
    // Захват снят: следующее нажатие не ловится.
    kbd_report(0);
    kbd_report(0, 0x1d);
    CHECK(!usb_map_capture_take(code));

    // Отмена: взвели и сняли - нажатие не ловится.
    kbd_report(0);
    usb_map_capture_arm();
    kbd_report(0);
    usb_map_capture_cancel();
    kbd_report(0, 0x1d);
    CHECK(!usb_map_capture_take(code));
    kbd_report(0);

    // Отчёт, оборванный переполнением (код 01), захват не продвигает.
    usb_map_capture_arm();
    kbd_report(0);
    kbd_report(0, 0x14, 0x01);
    CHECK(!usb_map_capture_take(code));
    kbd_report(0, 0x1d);
    CHECK(usb_map_capture_take(code));
    CHECK_EQ(code, 0x1d);
    kbd_report(0);
}

// F11 и F12 стоят выше раскладки: в матрицу не попадают, а дёргают линии
// машины.
void signal_key_tests() {
    keyboard_reset();
    usb_map_keyboard_release_all();
    const int reset0 = s_reset_requests;
    const int nmi0   = s_nmi_requests;

    // Первым делом: клавишу, зажатую к моменту подключения, сигналом не
    // считаем - иначе зажатая тройка сбрасывала бы плату по кругу.
    kbd_report(0, 0x44);
    CHECK_EQ(s_nmi_requests - nmi0, 0);
    kbd_report(0); // отпустили - теперь взведено

    kbd_report(0, 0x44); // F11
    CHECK_EQ(s_nmi_requests - nmi0, 1);
    // Клавиша держится - сигнал уже подан, повтора нет.
    kbd_report(0, 0x44);
    CHECK_EQ(s_nmi_requests - nmi0, 1);
    kbd_report(0);
    kbd_report(0, 0x44);
    CHECK_EQ(s_nmi_requests - nmi0, 2);
    CHECK_EQ(s_reset_requests - reset0, 0);

    kbd_report(0);
    kbd_report(0, 0x45); // F12
    CHECK_EQ(s_reset_requests - reset0, 1);
    CHECK_EQ(s_nmi_requests - nmi0, 2);

    // Ни та, ни другая в матрице не отзывается ничем.
    kbd_report(0, 0x44, 0x45);
    const uint8_t halfrows[8] = {0xfe, 0xfd, 0xfb, 0xf7, 0xef, 0xdf, 0xbf, 0x7f};
    for (uint8_t hi : halfrows)
        CHECK_EQ(kbd_read(hi), 0xff);

    // Устройство выдернули с зажатой клавишей: подключённое снова, оно
    // шлёт её же - сигнала быть не должно, пока не отпустят.
    usb_map_keyboard_release_all();
    kbd_report(0, 0x45);
    CHECK_EQ(s_reset_requests - reset0, 1);
    kbd_report(0);
    kbd_report(0, 0x45);
    CHECK_EQ(s_reset_requests - reset0, 2);
    kbd_report(0);

    // Полный сброс - только всей тройкой.
    const int hard0 = s_hard_requests;
    kbd_report(0x01, 0x4c); // Ctrl+Delete
    CHECK_EQ(s_hard_requests - hard0, 0);
    CHECK_EQ(kbd_read(0xef), 0xfd); // Delete прошёл в матрицу: CS+9
    kbd_report(0);
    kbd_report(0x05, 0x4c); // Ctrl+Alt+Delete
    CHECK_EQ(s_hard_requests - hard0, 1);
    // Delete в матрицу не идёт: ни CAPS SHIFT, ни "9".
    CHECK_EQ(kbd_read(0xfe), 0xff);
    CHECK_EQ(kbd_read(0xef), 0xff);
    // Ctrl при этом остаётся обычной клавишей - SYMBOL SHIFT.
    CHECK_EQ(kbd_read(0x7f), 0xfd);
    // Держат - повтора нет. Удержание отчётов не порождает вовсе, поэтому
    // и срок тут проверять не на чем: сигнал идёт по нажатию.
    kbd_report(0x05, 0x4c);
    CHECK_EQ(s_hard_requests - hard0, 1);
    kbd_report(0);
    kbd_report(0x05, 0x4c);
    CHECK_EQ(s_hard_requests - hard0, 2);
    kbd_report(0);

    // Win+F12 - вход в конфигуратор, и одиночного сброса при этом быть не
    // должно: иначе машина сбрасывалась бы дважды, своим сбросом и
    // перезагрузкой платы.
    const int config0 = s_config_requests;
    const int reset1  = s_reset_requests;
    kbd_report(0x08, 0x45); // левый Win + F12
    CHECK_EQ(s_config_requests - config0, 1);
    CHECK_EQ(s_reset_requests - reset1, 0);
    // Держат - повтора нет.
    kbd_report(0x08, 0x45);
    CHECK_EQ(s_config_requests - config0, 1);
    kbd_report(0);
    kbd_report(0x80, 0x45); // правый Win - то же самое
    CHECK_EQ(s_config_requests - config0, 2);
    kbd_report(0);

    // Без Win та же клавиша остаётся сбросом машины.
    kbd_report(0, 0x45);
    CHECK_EQ(s_reset_requests - reset1, 1);
    CHECK_EQ(s_config_requests - config0, 2);
    kbd_report(0);

    // F10 - остановка музыки: по нажатию, без повтора; с Win - тоже.
    const int stop0 = s_music_stops;
    kbd_report(0, 0x43);
    CHECK_EQ(s_music_stops - stop0, 1);
    kbd_report(0, 0x43);
    CHECK_EQ(s_music_stops - stop0, 1);
    kbd_report(0);
    kbd_report(0x08, 0x43);
    CHECK_EQ(s_music_stops - stop0, 2);
    kbd_report(0);

    // Win+F3 - дисководы A и B местами, по нажатию; F3 без Win - нет.
    const int swap0 = s_drive_swaps;
    kbd_report(0x08, 0x3c);
    CHECK_EQ(s_drive_swaps - swap0, 1);
    kbd_report(0x08, 0x3c);
    CHECK_EQ(s_drive_swaps - swap0, 1);
    kbd_report(0);
    kbd_report(0, 0x3c);
    CHECK_EQ(s_drive_swaps - swap0, 1);
    kbd_report(0);
}

// Фронты сигналов при перехвате клавиш: сочетание ловится фронтом всего
// сочетания, F12 без Win - фронтом самой F12.
void signal_edge_tests() {
    keyboard_reset();
    usb_map_keyboard_release_all();
    usb_map_set_key_mode(KeyMode::Normal);
    kbd_report(0);
    const int reset0  = s_reset_requests;
    const int config0 = s_config_requests;
    const int hard0   = s_hard_requests;

    // Win+F12, затем Win отпустили, F12 держится: сброса нет.
    kbd_report(0x08, 0x45);
    kbd_report(0, 0x45);
    CHECK_EQ(s_config_requests - config0, 1);
    CHECK_EQ(s_reset_requests - reset0, 0);
    kbd_report(0);

    // F12, затем к ней Win: сброс по F12, затем вход в конфигуратор.
    kbd_report(0, 0x45);
    kbd_report(0x08, 0x45);
    CHECK_EQ(s_reset_requests - reset0, 1);
    CHECK_EQ(s_config_requests - config0, 2);
    kbd_report(0);

    // Тройку держат, Alt отпустили и нажали снова: полный сброс второй раз.
    kbd_report(0x05, 0x4c);
    kbd_report(0x01, 0x4c);
    kbd_report(0x05, 0x4c);
    CHECK_EQ(s_hard_requests - hard0, 2);
    kbd_report(0);

    // Тройка зажата к подключению: сигнала нет; отпустили Delete - взведено,
    // нажали снова - сброс.
    usb_map_keyboard_release_all();
    kbd_report(0x05, 0x4c);
    CHECK_EQ(s_hard_requests - hard0, 2);
    kbd_report(0x05);
    kbd_report(0x05, 0x4c);
    CHECK_EQ(s_hard_requests - hard0, 3);
    kbd_report(0);

    // Win+F2 зажаты к подключению: режим прежний, сочетание сработает со
    // следующего нажатия.
    usb_map_keyboard_release_all();
    kbd_report(0x08, 0x3b);
    CHECK(usb_map_key_mode() == KeyMode::Normal);
    kbd_report(0x08, 0x3b);
    CHECK(usb_map_key_mode() == KeyMode::Normal);
    kbd_report(0x08);
    kbd_report(0x08, 0x3b);
    CHECK(usb_map_key_mode() == KeyMode::KempstonArrows);
    // F2, к которой потом добавили Win: тоже фронт сочетания.
    kbd_report(0);
    kbd_report(0, 0x3a);
    kbd_report(0x80, 0x3a);
    CHECK(usb_map_key_mode() == KeyMode::Normal);
    kbd_report(0);

    // Зажатая F11 к подключению не взводит сигналы, F2 с Win - взводит
    // только то, что не NMI и не сброс.
    usb_map_keyboard_release_all();
    const int nmi0 = s_nmi_requests;
    kbd_report(0, 0x44);
    kbd_report(0x08, 0x3b, 0x44);
    CHECK_EQ(s_nmi_requests - nmi0, 0);
    CHECK(usb_map_key_mode() == KeyMode::Normal);
    kbd_report(0);
    kbd_report(0, 0x44);
    CHECK_EQ(s_nmi_requests - nmi0, 1);
    kbd_report(0);
    usb_map_set_key_mode(KeyMode::Normal);
    joystick_reset();
}

// Отказные дескрипторы. До сих пор проверялись только заведомо годные, а
// код отказа разборщика выбрасывался: в журнале оставалось одно слово
// "НЕ РАЗОБРАН", и потолок номеров отчёта не отличить от незнакомой
// страницы назначений. Для пользователя это "клавиатура не работает".
void report_map_error_tests() {
    ReportMap map;

    // Пустой и нулевой длины - отказ до разборщика, код прошлого разбора не
    // меняется.
    CHECK(report_map_build(kKeyboardWithId, sizeof(kKeyboardWithId), map));
    const uint8_t after_good = report_map_last_error();
    CHECK(!report_map_build(nullptr, 0, map));
    CHECK_EQ(report_map_last_error(), after_good);
    CHECK(!report_map_build(kKeyboardWithId, 0, map));
    CHECK_EQ(report_map_last_error(), after_good);

    // Семнадцать номеров отчёта: потолок HID_MAX_REPORT_IDS - шестнадцать.
    // Комбо-приёмник "клавиатура плюс мышь плюс мультимедиа" с HID++
    // занимает больше восьми.
    constexpr uint8_t kIds = 16;
    uint8_t desc[512];
    uint16_t n = 0;
    desc[n++]  = 0x05;
    desc[n++]  = 0x01; // Usage Page (Generic Desktop)
    desc[n++]  = 0x09;
    desc[n++]  = 0x02; // Usage (Mouse)
    desc[n++]  = 0xa1;
    desc[n++]  = 0x01; // Collection (Application)
    for (uint8_t id = 1; id <= kIds + 1u; ++id) {
        desc[n++] = 0x85;
        desc[n++] = id; // Report ID
        desc[n++] = 0x05;
        desc[n++] = 0x09; // Usage Page (Button)
        desc[n++] = 0x09;
        desc[n++] = 0x01; // Usage (Button 1)
        desc[n++] = 0x15;
        desc[n++] = 0x00; // Logical Minimum 0
        desc[n++] = 0x25;
        desc[n++] = 0x01; // Logical Maximum 1
        desc[n++] = 0x75;
        desc[n++] = 0x01; // Report Size 1
        desc[n++] = 0x95;
        desc[n++] = 0x01; // Report Count 1
        desc[n++] = 0x81;
        desc[n++] = 0x02; // Input (Data, Variable, Absolute)
    }
    desc[n++] = 0xc0; // End Collection
    CHECK(!report_map_build(desc, n, map));
    CHECK_EQ(report_map_last_error(), 7u); // HID_PARSE_InsufficientReportIDItems
    std::printf("  %u report numbers: code %u\n", kIds + 1u, report_map_last_error());

    // Шестнадцать тем же дескриптором проходят: потолок именно
    // шестнадцать, а не "около".
    const uint16_t ceiling = static_cast<uint16_t>(n - 1u - 16u);
    uint8_t ok16[512];
    std::memcpy(ok16, desc, ceiling);
    ok16[ceiling] = 0xc0;
    CHECK(report_map_build(ok16, static_cast<uint16_t>(ceiling + 1u), map));
    // Код 8 - HID_PARSE_NoUnfilteredReportItems: отбор разбирает
    // поле на месте и всегда отвечает "не класть", поэтому удачный разбор в
    // этой сборке кончается именно им, а не нулём.
    CHECK_EQ(report_map_last_error(), 8u);
    std::printf("  report numbers: %u is code %u, %u is code 7\n", kIds, report_map_last_error(), kIds + 1u);

    // Обрыв посередине - ненулевой код, а не разобранная карта. Режем так,
    // чтобы последним остался незавершённый двухбайтовый предмет.
    CHECK(!report_map_build(desc, 7, map));
    CHECK(report_map_last_error() != 0u);
}

// Порт 0xFE занимается только под нажатой клавишей: на машине со своей
// клавиатурой его ведёт ULA, и занятый постоянно порт отдавал бы нашу
// страницу вместо неё на каждом чтении. Ради этого правила в keyboard.cpp
// заведены s_present, s_held и any_pressed, а исполнялось оно до сих пор
// только на плате: keyboard_attach в тестах не звали ни разу.
void keyboard_hold_tests() {
    const uint8_t port = devices::hid::kKeyboardPort;

    // Без attach нажатие порт не занимает: клавиатуры нет.
    keyboard_detach();
    keyboard_reset();
    uint32_t sets = g_port_page_sets[port];
    kbd_report(0, 0x04);
    CHECK_EQ(g_port_page_sets[port], sets);
    kbd_report(0);

    // После attach первое нажатие ставит страницу ровно один раз, второе её
    // не переставляет.
    keyboard_attach();
    sets            = g_port_page_sets[port];
    uint32_t clears = g_port_clears[port];
    kbd_report(0, 0x04);
    CHECK_EQ(g_port_page_sets[port], sets + 1u);
    CHECK(g_port_last_page == keyboard_page());
    kbd_report(0, 0x05);
    CHECK_EQ(g_port_page_sets[port], sets + 1u);

    // Отпускание всех клавиш порт снимает.
    kbd_report(0);
    CHECK_EQ(g_port_clears[port], clears + 1u);

    // Отключение под нажатой клавишей - тоже снимает: иначе страница осталась
    // бы висеть на порту ULA.
    kbd_report(0, 0x04);
    clears = g_port_clears[port];
    keyboard_detach();
    CHECK_EQ(g_port_clears[port], clears + 1u);

    // Снятие всего состояния оставляет порт снятым.
    keyboard_attach();
    kbd_report(0, 0x04);
    clears = g_port_clears[port];
    usb_map_keyboard_release_all();
    CHECK_EQ(g_port_clears[port], clears + 1u);
    keyboard_detach();
}

// Полный обход раскладки. До сих пор она сверялась десятком точек, причём
// только теми кодами, которые в ней ЕСТЬ. Код без записи ведёт себя как
// рабочая клавиша - молча ничего не нажимает, - и для пользователя это
// "клавиша не работает", неотличимо от промаха дескриптора и потери отчёта.
void keymap_sweep_tests() {
    keyboard_reset();
    const uint32_t unmapped_before = usb_map_unmapped_presses();
    uint32_t mapped                = 0;
    uint32_t unmapped              = 0;
    // С двух: 0 - "клавиши нет", 1 - ErrorRollOver, оба до раскладки.
    for (uint16_t code = 2; code < 256; ++code) {
        kbd_report(0, static_cast<uint8_t>(code));
        bool any = false;
        for (uint32_t p = 0; p < 256; ++p) {
            if (keyboard_page()[p] != 0xff) any = true;
        }
        if (any) {
            ++mapped;
        } else {
            ++unmapped;
        }
        kbd_report(0);
    }
    std::printf("  layout: with a record %u, without a record %u\n", mapped, unmapped);
    CHECK_EQ(mapped + unmapped, 254u);
    // Числа закреплены: опечатка в kKeymap сдвинет их, и это заметит прогон,
    // а не пользователь на машине.
    CHECK_EQ(mapped, 79u);
    CHECK_EQ(unmapped, 175u);
    // Счётчик платы растёт ровно на число кодов без записи.
    CHECK_EQ(usb_map_unmapped_presses() - unmapped_before, unmapped);

    // Поимённо: A есть, F1 нет.
    const uint32_t before_a = usb_map_unmapped_presses();
    kbd_report(0, 0x04);
    CHECK_EQ(keyboard_page()[0xfd], 0xfe);
    CHECK_EQ(usb_map_unmapped_presses(), before_a);
    kbd_report(0, 0x3a); // F1
    CHECK_EQ(usb_map_unmapped_presses(), before_a + 1u);

    // Обход мог взвести сигнальные клавиши: состояние снимается целиком.
    usb_map_keyboard_release_all();
}

// Клавиатура HID++: таблица функций и состояние Fn у каждой.
struct FnKeyboard {
    std::map<uint16_t, uint8_t> table;
    uint8_t state  = 1; // без Fn - мультимедиа
    uint8_t reply  = 0x11;
    bool silent    = false;
    bool refuse    = false;
    uint32_t asked = 0;
    uint32_t now   = 0;
    LogitechFn fn{};

    void run(uint16_t vid) {
        fn.start(vid, now);
        for (uint32_t i = 0; i < 100; ++i, now += 100000) {
            uint8_t q[LogitechFn::kReportBytes];
            if (!fn.next(now, q)) continue;
            ++asked;
            if (silent) continue;
            uint8_t a[20]   = {reply, 0xff, q[2], q[3]};
            const bool host = table.count(0x40a3) != 0;
            if (q[2] == 0) {
                const auto it = table.find(static_cast<uint16_t>(q[4] << 8 | q[5]));
                a[4]          = it != table.end() ? it->second : uint8_t{0};
            } else if (refuse) {
                a[2] = 0xff;
                a[3] = q[2];
                a[4] = q[3];
                a[5] = 5;
            } else {
                if (q[3] >> 4 == 1) state = q[host ? 5 : 4];
                a[4] = host ? uint8_t{0} : state;
                a[5] = state;
            }
            const uint8_t key[9] = {1, 0, 0, 4};
            fn.report(key, sizeof(key));
            fn.report(a, 3);
            fn.report(a, reply == 0x11 ? 20 : 7);
        }
    }
};

void logitech_fn_tests() {
    FnKeyboard k380;
    k380.table = {{0x40a2, 0x0b}};
    k380.run(0x046d);
    CHECK_EQ(k380.state, 0u);
    CHECK_EQ(k380.asked, 4u); // две функции, переключение, проверка

    FnKeyboard hosts;
    hosts.table = {{0x40a3, 7}, {0x40a0, 9}};
    hosts.reply = 0x10;
    hosts.run(0x046d);
    CHECK_EQ(hosts.state, 0u);

    FnKeyboard other;
    other.table = {{0x40a2, 0x0b}};
    other.run(0x04e8);
    CHECK_EQ(other.asked, 0u);

    FnKeyboard none;
    none.run(0x046d);
    CHECK_EQ(none.asked, 3u);

    FnKeyboard refuses;
    refuses.table  = {{0x40a3, 7}};
    refuses.refuse = true;
    refuses.run(0x046d);
    CHECK_EQ(refuses.state, 1u);
    CHECK_EQ(refuses.asked, 4u);

    FnKeyboard mute;
    mute.silent = true;
    mute.run(0x046d);
    CHECK_EQ(mute.asked, 3u);
}

// Клавиатура с номерами отчётов: 1 - клавиши, 2 - мультимедиа разрядами.
void fkey_map_tests() {
    static constexpr uint8_t kDesc[] = {0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01, 0x75, 0x01, 0x95, 0x08, 0x05, 0x07, 0x19, 0xe0,
                                        0x29, 0xe7, 0x15, 0x00, 0x25, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x03, 0x95, 0x06,
                                        0x75, 0x08, 0x15, 0x00, 0x26, 0xff, 0x00, 0x05, 0x07, 0x19, 0x00, 0x29, 0xff, 0x81, 0x00, 0xc0};
    ReportMap map;
    CHECK(report_map_build(kDesc, sizeof(kDesc), map));
    const auto media = [](uint8_t bit) { return std::array<uint8_t, 4>{2, static_cast<uint8_t>(1u << bit), 0, 0}; };
    const std::array<uint8_t, 4> none{2, 0, 0, 0};
    const auto key = [](uint8_t mod, uint8_t code) { return std::array<uint8_t, 9>{1, mod, 0, code, 0, 0, 0, 0, 0}; };
    CHECK_EQ(fkey_code(none.data(), 4), 0u);
    CHECK(fkey_code(media(0).data(), 4) != fkey_code(media(1).data(), 4));

    FKeySetup s;
    const auto feed = [&](const auto& r) { return s.report(map, r.data(), static_cast<uint16_t>(r.size())); };
    CHECK(!feed(media(0)));
    s.start();
    feed(key(0, 0x28)); // Enter - не ответ
    CHECK_EQ(s.at(), 0);
    feed(media(0));
    feed(media(0)); // держат
    CHECK_EQ(s.at(), 1);
    feed(none);
    feed(media(0));
    CHECK(s.at() == 1 && s.note() == FKeySetup::Note::Used);
    feed(none);
    CHECK(feed(key(8, 0x2b))); // Win+Tab
    CHECK(s.at() == 1 && s.note() == FKeySetup::Note::Ordinary);
    CHECK(!feed(key(0, 0)));
    CHECK(feed(key(0, 0x3b))); // F2 шлёт сама
    CHECK(!feed(key(0, 0)));
    CHECK(s.at() == 2 && s.key(1) == FKeySetup::Key::Own && s.note() == FKeySetup::Note::None);
    feed(media(1));
    feed(none);
    while (!s.done()) {
        s.skip();
    }
    CHECK(s.key(2) == FKeySetup::Key::Set && s.key(11) == FKeySetup::Key::Skipped);
    CHECK(!feed(media(5)));

    FKeyRemap r;
    uint16_t len     = 0;
    const auto remap = [&](const auto& p) {
        len = static_cast<uint16_t>(p.size());
        return r.report(map, s.codes(), p.data(), len);
    };
    // Первой нажата F: отчёт клавиш собран с нуля.
    const uint8_t* out = remap(media(0));
    CHECK(len == 9 && out[0] == 1 && out[1] == 0 && out[3] == 0x3a);
    out = remap(none);
    CHECK(len == 9 && out[3] == 0);
    // Вместе с Win; отпускание Win при зажатой F.
    remap(key(8, 0));
    out = remap(media(1));
    CHECK(len == 9 && out[1] == 8 && out[3] == 0x3c);
    out = remap(key(0, 4));
    CHECK(out[1] == 0 && out[3] == 4 && out[4] == 0x3c);
    out = remap(none);
    CHECK(out[3] == 4 && out[4] == 0);
    // Чужая мультимедиа - как есть.
    const auto other = media(6);
    CHECK(remap(other) == other.data());
    CHECK(remap(none) == none.data());
}

} // namespace

// Клавиатура машины: сочетание действует после 0.3 с и по отпусканию.
struct HostKeysBench {
    using Action = HostKeys::Action;
    HostKeys keys;
    uint32_t now = 5000;

    Action step(uint8_t zxc, uint8_t digits, uint8_t other = 0, uint8_t fresh = 0xff) {
        HostKeys::Rows r{};
        r.pressed[0]  = zxc;
        r.pressed[4]  = digits;
        r.pressed[6]  = other;
        r.fresh       = fresh;
        now          += 10000;
        return keys.poll(r, now);
    }
    // Держать ms, по дороге ничего не должно сработать.
    void hold(uint32_t ms, uint8_t zxc, uint8_t digits, uint8_t other = 0) {
        for (uint32_t i = 0; i < ms / 10u; ++i) {
            CHECK(step(zxc, digits, other) == Action::None);
        }
    }
    // Нажать с отпущенных, подержать, отпустить.
    Action press(uint32_t ms, uint8_t zxc, uint8_t digits, uint8_t other = 0) {
        step(0, 0);
        hold(50, zxc, 0);
        hold(ms, zxc, digits, other);
        hold(20, 0x02, 0);
        return step(0, 0);
    }
};

void host_keys_tests() {
    using Action = HostKeys::Action;
    HostKeysBench b;
    CHECK(b.press(400, 0x0e, 0x01) == Action::Reset);
    CHECK(b.step(0, 0) == Action::None); // один раз
    CHECK(b.press(400, 0x0e, 0x02) == Action::Nmi);
    CHECK(b.press(400, 0x0e, 0x04) == Action::SoundReset);
    CHECK(b.press(400, 0x0e, 0x03) == Action::Setup);
    // Матрица без диодов.
    CHECK(b.press(400, 0x0e, 0x0e) == Action::Nmi);
    CHECK(b.press(400, 0x0f, 0x0f) == Action::Setup);
    // Коротко, без одной из ZXC, с лишней клавишей - ничего.
    CHECK(b.press(250, 0x0e, 0x01) == Action::None);
    CHECK(b.press(400, 0x06, 0x01) == Action::None);
    CHECK(b.press(400, 0x0e, 0x01, 0x01) == Action::None);
    CHECK(b.press(400, 0x0e, 0x00) == Action::None);

    // 0 и 9 нажимают и отпускают не разом.
    b.hold(500, 0x0e, 0x01);
    b.hold(400, 0x0e, 0x03);
    b.hold(500, 0x0e, 0x02);
    CHECK(b.step(0, 0) == Action::Setup);

    // Машина перестала читать клавиатуру: отменено до нового нажатия.
    b.hold(400, 0x0e, 0x01);
    CHECK(b.step(0x0e, 0x01, 0, 0) == Action::None);
    b.hold(400, 0x0e, 0x01);
    CHECK(b.step(0, 0) == Action::None);
    CHECK(b.press(400, 0x0e, 0x01) == Action::Reset);

    // Зажато с включения.
    HostKeysBench boot;
    boot.hold(1000, 0x0e, 0x01);
    CHECK(boot.step(0, 0) == Action::None);
    CHECK(boot.press(400, 0x0e, 0x01) == Action::Reset);
}

// Машина с KEY-SCAN из ПЗУ: ряды по очереди раз в кадр до третьей клавиши.
struct RomScanBench {
    using Action = HostKeys::Action;
    devices::hid::MatrixWatch watch;
    HostKeys keys;
    uint32_t now   = 5000;
    bool asked     = false;
    uint32_t typed = 0; // кадров, где ПЗУ приняло бы клавишу
    uint32_t lose  = 0; // ответов платы подряд, которые перебила ULA
    uint32_t lost  = 0;
    bool brk       = false; // между кадрами - проверка BREAK

    Action frame(uint8_t zxc, uint8_t digits) {
        uint32_t down = 0;
        bool shift    = false;
        for (uint32_t r = 0; r < 8 && down < 3; ++r) {
            const uint8_t row = r == 0 ? zxc : r == 4 ? digits : uint8_t{0};
            uint8_t seen      = static_cast<uint8_t>(~row);
            if (asked) {
                asked = false;
                if (lost < lose) {
                    ++lost;
                } else {
                    seen = devices::hid::MatrixWatch::kTwoKeys;
                    lost = 0;
                }
            } else {
                asked = watch.read(static_cast<uint8_t>(~(1u << r)), seen, now);
            }
            for (uint32_t b = 0; b < 5; ++b) {
                if ((seen >> b & 1u) == 0) ++down;
            }
            if (r == 0 && (seen & 1u) == 0) shift = true;
            now += 17;
        }
        if (down == 1 || (down == 2 && shift)) ++typed;
        if (brk && !asked) CHECK(!watch.read(0x7f, 0xff, now));
        const Action first   = keys.poll(watch.rows(now), now);
        now                 += 10000;
        const Action second  = keys.poll(watch.rows(now), now);
        now                 += 10000;
        return first != Action::None ? first : second;
    }
    Action press(uint8_t zxc, uint8_t digits) {
        Action a = Action::None;
        for (uint32_t i = 0; i < 10; ++i) {
            frame(0, 0);
        }
        typed = 0;
        for (uint32_t i = 0; i < 5; ++i) {
            frame(kZxcRow, 0);
        }
        for (uint32_t i = 0; i < 25; ++i) {
            CHECK(frame(zxc, digits) == Action::None);
        }
        for (uint32_t i = 0; i < 5; ++i) {
            frame(kZxcRow, 0);
        }
        CHECK(typed == 0);
        for (uint32_t i = 0; i < 5 && a == Action::None; ++i) {
            a = frame(0, 0);
        }
        return a;
    }
    static constexpr uint8_t kZxcRow = devices::hid::MatrixWatch::kZxc;
};

void rom_scan_tests() {
    using Action = HostKeys::Action;
    RomScanBench b;
    CHECK(b.press(0x0e, 0x01) == Action::Reset);
    CHECK(b.press(0x0e, 0x02) == Action::Nmi);
    CHECK(b.press(0x0e, 0x04) == Action::SoundReset);
    CHECK(b.press(0x0e, 0x03) == Action::Setup);
    CHECK(b.press(0x0e, 0x0e) == Action::Nmi);
    CHECK(b.press(0x0f, 0x0f) == Action::Setup);
    CHECK(b.press(0x0e, 0x00) == Action::None);

    // Проходит один ответ из трёх; работает программа на BASIC.
    b.lose = 2;
    b.brk  = true;
    CHECK(b.press(0x0e, 0x01) == Action::Reset);
    CHECK(b.press(0x0e, 0x0e) == Action::Nmi);
    CHECK(b.press(0x0f, 0x0f) == Action::Setup);

    // Программа читает и другой ряд: плата не вмешивается.
    devices::hid::MatrixWatch game;
    for (uint32_t t = 1000000; t < 1200000; t += 20000) {
        CHECK(!game.read(0xf7, 0xff, t));
        CHECK(!game.read(0xfe, 0xf1, t + 20));
    }
}

void run_hid_tests() {
    std::printf("hid: response pages, joystick and the USB layout\n");
    keyboard_tests();
    mouse_tests();
    joystick_tests();
    usb_map_tests();
    keymap_sweep_tests();
    keyboard_hold_tests();
    modifier_role_tests();
    signal_key_tests();
    key_mode_tests();
    key_capture_tests();
    key_mode_takes_port_without_gamepad();
    key_mode_drops_on_any_reset();
    mouse_boot_tests();
    mouse_pace_tests();
    mouse_absolute_tests();
    mouse_second_attach_tests();
    mouse_wheel_report_tests();
    mouse_tuning_tests();
    mouse_autoswap_tests();
    mouse_cut_descriptor_tests();
    mouse_parser_ceiling_tests();
    mouse_collection_choice_tests();
    mouse_two_sources_tests();
    mouse_report_id_tests();
    boot_protocol_tests();
    gamepad_tests();
    gamepad_system_tests();
    gamepad_modifier_tests();
    gamepad_mouse_tests();
    keyboard_descriptor_tests();
    keyboard_boot_short_tests();
    keyboard_map_matches_boot_tests();
    signal_edge_tests();
    report_map_error_tests();
    logitech_fn_tests();
    fkey_map_tests();
    host_keys_tests();
    rom_scan_tests();
}
