// SPDX-License-Identifier: MIT
#pragma once

// Страница меню конфигуратора: MOUSE.

#include "setup/pages/menu_item.h"

namespace setup::pages {

inline constexpr MenuItemDesc kMouseItems[] = {
    kBackItem,
    kBlankItem,
    {T::Field, "USB_MOUSE", 0, "USB MOUSE", "USB MOUSE AS KEMPSTON MOUSE."},
    {T::Field, "MOUSE_SPEED", 0, "SPEED", "IN QUARTERS: 4 IS ONE TO ONE, 8 IS TWICE AS FAST."},
    {T::Field, "MOUSE_SWAP_BUTTONS", 0, "SWAP BUTTONS", "SWAP THE LEFT AND RIGHT BUTTONS."},
    {T::Field, "MOUSE_AUTOSWAP", 0, "AUTOSWAP", "BOTH BUTTONS HALF A SECOND SWAP LEFT AND RIGHT UNTIL POWER OFF."},
};

} // namespace setup::pages