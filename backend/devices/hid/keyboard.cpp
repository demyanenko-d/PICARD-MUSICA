// SPDX-License-Identifier: MIT
#include "devices/hid/keyboard.h"

#include "platform/compiler.h"

#include "devices/hal/z80_ports.h"

namespace devices::hid {
namespace {

// Разряды 0..4 - клавиши, старшие три подняты, чтобы И по строкам их не
// гасило. s_rows - сумма: клавиатура USB (s_kbd) и клавиши от геймпадов.
uint8_t s_rows[kKeyboardRows] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
uint8_t s_kbd[kKeyboardRows]  = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
// Клавиши от геймпадов по гнезду, единица - нажата.
uint8_t s_pad[kKeyboardPadSources][kKeyboardRows] = {};
uint8_t s_remote[kKeyboardRows]                   = {}; // команды порта журнала, единица - нажата

// Нули значат "нажато всё", поэтому страницу заполняет keyboard_reset и
// каждая смена состояния.
alignas(256) SOUNDSINTH_BSS_SECTION("hid_kbd_page") uint8_t s_page[256];

bool s_present = false;
bool s_held    = false;

// Значение ячейки - И по полустрокам, чьи разряды в hi нулевые. Ячейки
// связаны между собой: если r - младший нулевой разряд hi, то его набор
// нулевых разрядов это r плюс набор у hi | (1 << r), а тот больше hi и
// посчитан раньше. Обход сверху вниз даёт 255 шагов по одному И вместо
// 2048, а зовётся это на каждое нажатие и каждое отпускание, причём
// страницу автомат шины читает прямо во время перезаписи.
static_assert(kKeyboardRows == 8, "the hi bits are the half-rows themselves");
void rebuild() {
    s_page[0xff] = 0xff; // нулевых разрядов нет, гасить нечем
    for (int32_t hi = 0xfe; hi >= 0; --hi) {
        uint32_t r = 0;
        while ((static_cast<uint32_t>(hi) & (1u << r)) != 0u) {
            ++r;
        }
        s_page[hi] = static_cast<uint8_t>(s_page[static_cast<uint32_t>(hi) | (1u << r)] & s_rows[r]);
    }
}

void hold_port(bool hold) {
    if (hold == s_held) return;
    s_held = hold;
    if (hold) {
        hal::z80_port_set_read_page(kKeyboardPort, s_page);
    } else {
        hal::z80_port_clear_read(kKeyboardPort);
    }
}

bool any_pressed(const uint8_t (&rows)[kKeyboardRows]) {
    for (const uint8_t r : rows) {
        if ((r & kKeyboardKeyMask) != kKeyboardKeyMask) return true;
    }
    return false;
}

// Свести клавиатуру и геймпады. Геймпад держит порт и без клавиатуры USB: его
// клавиши назначил пользователь.
void publish() {
    uint8_t pad_any = 0;
    bool changed    = false;
    for (uint32_t r = 0; r < kKeyboardRows; ++r) {
        uint8_t pressed = s_remote[r];
        for (const auto& slot : s_pad) {
            pressed = static_cast<uint8_t>(pressed | slot[r]);
        }
        pad_any            = static_cast<uint8_t>(pad_any | pressed);
        const uint8_t next = static_cast<uint8_t>(s_kbd[r] & ~pressed);
        if (next == s_rows[r]) continue;
        s_rows[r] = next;
        changed   = true;
    }
    if (changed) rebuild();
    hold_port((s_present && any_pressed(s_kbd)) || (pad_any & kKeyboardKeyMask) != 0);
}

} // namespace

void keyboard_reset() {
    for (uint8_t& r : s_kbd) {
        r = 0xff;
    }
    // Страница в .bss - нули, то есть "нажато всё": собрать её до того, как
    // publish отдаст порт.
    rebuild();
    publish();
}

void keyboard_set_key(uint8_t row, uint8_t key, bool pressed) {
    if (row >= kKeyboardRows || key >= kKeyboardKeysPerRow) return;
    const uint8_t mask = static_cast<uint8_t>(1u << key);
    s_kbd[row]         = pressed ? static_cast<uint8_t>(s_kbd[row] & ~mask) : static_cast<uint8_t>(s_kbd[row] | mask);
    publish();
}

void keyboard_set_rows(const uint8_t (&rows)[kKeyboardRows]) {
    for (uint32_t r = 0; r < kKeyboardRows; ++r) {
        s_kbd[r] = static_cast<uint8_t>(rows[r] | kKeyboardIdleMask);
    }
    publish();
}

void keyboard_set_pad_rows(uint8_t slot, const uint8_t (&pressed)[kKeyboardRows]) {
    if (slot >= kKeyboardPadSources) return;
    for (uint32_t r = 0; r < kKeyboardRows; ++r) {
        s_pad[slot][r] = static_cast<uint8_t>(pressed[r] & kKeyboardKeyMask);
    }
    publish();
}

void keyboard_set_remote_rows(const uint8_t (&pressed)[kKeyboardRows]) {
    for (uint32_t r = 0; r < kKeyboardRows; ++r) {
        s_remote[r] = static_cast<uint8_t>(pressed[r] & kKeyboardKeyMask);
    }
    publish();
}

const uint8_t* keyboard_page() {
    return s_page;
}

void keyboard_attach() {
    s_present = true;
    keyboard_reset();
}

void keyboard_detach() {
    s_present = false;
    publish();
}

} // namespace devices::hid
