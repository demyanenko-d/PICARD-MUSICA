// SPDX-License-Identifier: MIT
#include "devices/hid/mouse.h"

#include "platform/compiler.h"

#include "devices/hal/z80_ports.h"

namespace devices::hid {
namespace {

// Заполняется mouse_reset: незанятые сочетания старшего байта отвечают
// 0xFF, три занятых - счётчиками и кнопками.
alignas(256) SOUNDSINTH_BSS_SECTION("hid_mouse_page") uint8_t s_page[256];

uint8_t s_x = 0;
uint8_t s_y = 0;

// Кнопки и колесо делят байт, поэтому хранятся врозь и сводятся при
// записи: иначе одно затирало бы другое.
uint8_t s_buttons = kMouseButtonsIdle; // И по всем мышам
uint8_t s_source_buttons[kMouseSources];
uint8_t s_pad_buttons = 0; // от геймпадов, единица - нажата
bool s_attached       = false;
bool s_allowed        = false;           // настройка USB_MOUSE
uint8_t s_wheel       = kMouseWheelMask; // до первого щелчка байт как неподведённая шина

void publish_buttons() {
    s_page[kMouseHiButtons] = static_cast<uint8_t>((s_buttons & ~s_pad_buttons & ~kMouseWheelMask) | (s_wheel & kMouseWheelMask));
}

} // namespace

void mouse_reset() {
    for (uint8_t& b : s_page) {
        b = 0xff;
    }
    s_x       = 0;
    s_y       = 0;
    s_buttons = kMouseButtonsIdle;
    for (uint8_t& b : s_source_buttons) {
        b = kMouseButtonsIdle;
    }
    s_wheel           = kMouseWheelMask;
    s_page[kMouseHiX] = s_x;
    s_page[kMouseHiY] = s_y;
    publish_buttons();
}

void mouse_move(int8_t dx, int8_t dy) {
    s_x = static_cast<uint8_t>(s_x + static_cast<uint8_t>(dx));
    s_y = static_cast<uint8_t>(s_y + static_cast<uint8_t>(dy));
    // Порядок не важен: счётчики независимы, а чтение берёт один байт.
    s_page[kMouseHiX] = s_x;
    s_page[kMouseHiY] = s_y;
}

void mouse_set_buttons(uint8_t mask, uint8_t source) {
    if (source >= kMouseSources) return;
    s_source_buttons[source] = mask;
    uint8_t all              = kMouseButtonsIdle;
    for (const uint8_t b : s_source_buttons) {
        all &= b;
    }
    s_buttons = all;
    publish_buttons();
}

void mouse_set_pad_buttons(uint8_t pressed) {
    if (pressed == s_pad_buttons) return;
    s_pad_buttons = pressed;
    publish_buttons();
}

void mouse_wheel(int8_t clicks) {
    if (clicks == 0) return;
    s_wheel = static_cast<uint8_t>(s_wheel + static_cast<uint8_t>(clicks) * kMouseWheelStep);
    publish_buttons();
}

const uint8_t* mouse_page() {
    return s_page;
}

// Счётчики свободно бегущие и не сбрасываются ни второй мышью, ни
// переподключением (сон приёмника): сброс дал бы программе скачок
// координат. Сбрасываются кнопки и колесо.
void mouse_attach() {
    if (s_attached) return;
    const uint8_t x = s_x;
    const uint8_t y = s_y;
    mouse_reset();
    s_x               = x;
    s_y               = y;
    s_page[kMouseHiX] = s_x;
    s_page[kMouseHiY] = s_y;
    hal::z80_port_set_read_page(kMousePort, s_page);
    s_attached = true;
}

// Мышь ушла. С настройкой USB_MOUSE порт остаётся за платой и отвечает
// покоем (кнопки отпущены): иначе программа читает неподведённую шину и видит
// нажатыми все кнопки. Без настройки порт отдаётся машине.
void mouse_detach() {
    if (s_allowed) {
        for (uint8_t& b : s_source_buttons) {
            b = kMouseButtonsIdle;
        }
        s_buttons     = kMouseButtonsIdle;
        s_pad_buttons = 0;
        publish_buttons();
        return;
    }
    hal::z80_port_clear_read(kMousePort);
    s_attached = false;
}

bool mouse_attached() {
    return s_attached;
}

// Настройка включена - порт сразу за платой (покой до первой мыши).
void mouse_set_allowed(bool on) {
    s_allowed = on;
    if (on) {
        mouse_attach();
    } else {
        mouse_detach();
    }
}

bool mouse_allowed() {
    return s_allowed;
}

} // namespace devices::hid
