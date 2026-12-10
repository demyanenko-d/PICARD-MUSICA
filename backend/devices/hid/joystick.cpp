// SPDX-License-Identifier: MIT
#include "devices/hid/joystick.h"

#include "platform/log.h"

#include "devices/hal/z80_ports.h"

namespace devices::hid {
namespace {

uint8_t s_pad[kJoyPadSources] = {}; // геймпады, по гнезду
uint8_t s_keys                = 0;  // клавиатура в режиме Kempston
uint8_t s_bits                = 0;  // что отдаётся на порт
bool s_pad_held               = false;
bool s_keys_held              = false;
bool s_allowed                = false; // настройка USB_GAMEPAD
bool s_wide                   = false; // настройка JOY_8BIT, только для клавиш

uint8_t pad_bits() {
    uint8_t bits = 0;
    for (const uint8_t b : s_pad) {
        bits = static_cast<uint8_t>(bits | b);
    }
    return bits;
}

bool attached() {
    return s_pad_held || s_keys_held;
}

// Свести источники и отдать на порт. Противоположные направления разом не
// отдаются: у настоящего джойстика так не бывает, и игры на этом
// спотыкаются. Чистится сумма: по слагаемым стрелка клавиатуры и ось
// геймпада дали бы на порт оба направления.
void publish() {
    uint8_t keys = s_keys;
    if (!s_wide) keys &= static_cast<uint8_t>(kJoyRight | kJoyLeft | kJoyDown | kJoyUp | kJoyFire);
    const uint8_t pad = pad_bits();
    uint8_t bits      = static_cast<uint8_t>(pad | keys);
    if ((bits & (kJoyLeft | kJoyRight)) == (kJoyLeft | kJoyRight)) bits &= static_cast<uint8_t>(~(kJoyLeft | kJoyRight));
    if ((bits & (kJoyUp | kJoyDown)) == (kJoyUp | kJoyDown)) bits &= static_cast<uint8_t>(~(kJoyUp | kJoyDown));
    if (bits == s_bits) return;
    s_bits = bits;
    if (attached()) hal::z80_port_set_read(kJoystickPort, bits);
    // На каждое изменение: строк столько же, сколько нажатий и отпусканий.
    // По port held видно, занят ли порт ответом: игра не слушается или не
    // опрашивает Kempston.
    debug_logf("hid: kempston bits %02X (keys %02X, pad %02X), port held: keys %u pad %u\n", bits, s_keys, pad, s_keys_held ? 1u : 0u, s_pad_held ? 1u : 0u);
}

// Источник занимает порт или отпускает его. Отпущенный источник гасит свои
// разряды; порт снимается, когда его не держит никто.
void hold(bool& held, uint8_t* source, uint8_t sources, bool on) {
    held = on;
    if (on) {
        hal::z80_port_set_read(kJoystickPort, s_bits);
        return;
    }
    for (uint8_t i = 0; i < sources; ++i) {
        source[i] = 0;
    }
    publish();
    if (!attached()) hal::z80_port_clear_read(kJoystickPort);
}

} // namespace

void joystick_reset() {
    for (uint8_t& b : s_pad) {
        b = 0;
    }
    s_keys = 0;
    s_bits = 0;
    if (attached()) hal::z80_port_set_read(kJoystickPort, 0);
}

void joystick_set_pad(uint8_t slot, uint8_t bits) {
    if (slot >= kJoyPadSources) return;
    s_pad[slot] = bits;
    publish();
}

void joystick_set_keys(uint8_t bits) {
    s_keys = bits;
    publish();
}

uint8_t joystick_state() {
    return s_bits;
}

void joystick_attach() {
    hold(s_pad_held, s_pad, kJoyPadSources, true);
}

void joystick_detach() {
    hold(s_pad_held, s_pad, kJoyPadSources, false);
}

void joystick_keys_attach() {
    hold(s_keys_held, &s_keys, 1, true);
}

void joystick_keys_detach() {
    hold(s_keys_held, &s_keys, 1, false);
}

bool joystick_keys_held() {
    return s_keys_held;
}

bool joystick_pad_held() {
    return s_pad_held;
}

void joystick_set_allowed(bool on) {
    s_allowed = on;
}

bool joystick_allowed() {
    return s_allowed;
}

void joystick_set_wide(bool on) {
    s_wide = on;
    publish();
}

} // namespace devices::hid
