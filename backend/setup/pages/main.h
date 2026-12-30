// SPDX-License-Identifier: MIT
#pragma once

// Страница меню конфигуратора: главный экран SETUP - только разделы. У
// раздела с ключом справа его главное значение.

#include "setup/pages/menu_item.h"

namespace setup::pages {

inline constexpr MenuItemDesc kMainItems[] = {
    {T::Submenu, "DISKSYS", kMenuMachine, "MACHINE", "DISK SYSTEM AND ITS ROM, MACHINE ROM AND SLOTS, RESET SIGNAL."},
    {T::Submenu, nullptr, kMenuStorage, "STORAGE", "DIVMMC CARDS, Z-CONTROLLER, SD CARD CLOCK. CARD AND USB DISK CHECKS."},
    {T::Submenu, nullptr, kMenuSound, "SOUND", "GENERAL SOUND, AY, SAA1099, COVOX, SOUNDRIVE. PLAYER, AUDIO TEST."},
    {T::Submenu, "KEYBOARD_LAYOUT", kMenuKeyboard, "KEYBOARD", "USB KEYBOARD: LAYOUT, SHIFT KEYS, JOYSTICK KEYS FOR WIN+F2."},
    {T::Submenu, "USB_MOUSE", kMenuMouse, "MOUSE", "USB MOUSE AS KEMPSTON MOUSE."},
    {T::Submenu, "USB_GAMEPAD", kMenuGamepad, "GAMEPAD", "USB GAMEPAD AS KEMPSTON JOYSTICK: PROFILES AND PROFILE FILES."},
    {T::Submenu, "WIFI", kMenuWifi, "WI-FI", "WI-FI MODULE: NETWORK, PASSWORD, AT TERMINAL."},
    {T::Tool, nullptr, tool(ui::ToolId::Bluetooth), "BLUETOOTH", "USB BLUETOOTH ADAPTER: SEARCH FOR KEYBOARDS, MICE, GAMEPADS."},
    {T::Submenu, nullptr, kMenuBoard, "BOARD", "BOARD AND USB INFO, PSRAM CLOCK AND TEST, BOARD LOG."},
    kBlankItem,
    {T::Submenu, nullptr, kMenuPresets, "PRESETS", "READY SETS: MUSICA ONLY, DIVMMC, TR-DOS. SAVE KEEPS THE CHOICE."},
    {T::Save, nullptr, 0, "SAVE [S]", "SAVE THE SETTINGS AND RESTART THE MACHINE."},
    {T::Exit, nullptr, 0, "EXIT WITHOUT SAVE [Q]", "FORGET THE CHANGES AND RESTART THE MACHINE."},
};

} // namespace setup::pages
