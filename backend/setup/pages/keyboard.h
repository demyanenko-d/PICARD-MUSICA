// SPDX-License-Identifier: MIT
#pragma once

// Страница меню конфигуратора: KEYBOARD и таблица KEYBOARD JOYSTICK.

#include "setup/pages/menu_item.h"

namespace setup::pages {

// Модификаторы: сначала левые, затем правые. Левый Shift не настраивается.
inline constexpr MenuItemDesc kKeyboardItems[] = {
    SOUNDSINTH_BACK,
    {T::Field, "KEYBOARD_LAYOUT", 0, "LAYOUT", "USB KEYBOARD LAYOUT. NONE TURNS THE KEYBOARD OFF."},
    {T::Field, "MOD_LEFT_CTRL", 0, "LEFT CTRL", "WHAT THE LEFT CTRL BECOMES."},
    {T::Field, "MOD_LEFT_ALT", 0, "LEFT ALT", "WHAT THE LEFT ALT BECOMES."},
    {T::Field, "MOD_RIGHT_SHIFT", 0, "RIGHT SHIFT", "WHAT THE RIGHT SHIFT BECOMES."},
    {T::Field, "MOD_RIGHT_CTRL", 0, "RIGHT CTRL", "WHAT THE RIGHT CTRL BECOMES."},
    {T::Field, "MOD_RIGHT_ALT", 0, "RIGHT ALT", "WHAT THE RIGHT ALT BECOMES."},
    {T::Blank, nullptr, 0, nullptr, nullptr},
    {T::Submenu, nullptr, kMenuKeyJoy, "KEYBOARD JOYSTICK", "KEYS THAT ACT AS KEMPSTON JOYSTICK IN THE WIN+F2 MODE."},
};

inline constexpr const char* kJoyKeyHelp = "ENTER: PRESS A NEW KEY. DEL: CLEAR. FIRE2..4 NEED 8 BIT KEMPSTON ABOVE.";

inline constexpr MenuItemDesc kKeyJoyItems[] = {
    SOUNDSINTH_BACK,
    {T::Field, "JOY_8BIT", 0, "8 BIT KEMPSTON", "BITS 5..7 ARE FIRE2..FIRE4. OFF: ZERO, AS A SIMPLE INTERFACE."},
    {T::Blank, nullptr, 0, nullptr, nullptr},
    {T::Header, nullptr, 0, nullptr, nullptr},
    {T::KeyRow, "JOY_RIGHT 1", 0, "RIGHT", kJoyKeyHelp},
    {T::KeyRow, "JOY_LEFT 1", 0, "LEFT", kJoyKeyHelp},
    {T::KeyRow, "JOY_DOWN 1", 0, "DOWN", kJoyKeyHelp},
    {T::KeyRow, "JOY_UP 1", 0, "UP", kJoyKeyHelp},
    {T::KeyRow, "JOY_FIRE 1", 0, "FIRE", kJoyKeyHelp},
    {T::KeyRow, "JOY_FIRE2 1", 0, "FIRE2", kJoyKeyHelp},
    {T::KeyRow, "JOY_FIRE3 1", 0, "FIRE3", kJoyKeyHelp},
    {T::KeyRow, "JOY_FIRE4 1", 0, "FIRE4", kJoyKeyHelp},
};

} // namespace setup::pages
