// SPDX-License-Identifier: MIT
#pragma once

// Страница меню конфигуратора: GAMEPAD.

#include "setup/pages/menu_item.h"

namespace setup::pages {

inline constexpr MenuItemDesc kGamepadItems[] = {
    kBackItem,
    kBlankItem,
    {T::Field, "USB_GAMEPAD", 0, "USB GAMEPAD", "USB GAMEPAD AS KEMPSTON JOYSTICK."},
    {T::Tool, nullptr, tool(ui::ToolId::PadMap), "GAMEPAD PROFILES", "BUTTONS AND STICKS TO KEMPSTON OR KEYS, 3 PROFILES, FILES. WIN+F4..F9 SWITCH."},
};

} // namespace setup::pages
