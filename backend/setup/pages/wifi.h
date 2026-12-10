// SPDX-License-Identifier: MIT
#pragma once

// Страница меню конфигуратора: WI-FI и терминал модуля.

#include "setup/pages/menu_item.h"

namespace setup::pages {

inline constexpr MenuItemDesc kWifiItems[] = {
    SOUNDSINTH_BACK,
    {T::Field, "WIFI", 0, "WI-FI", "WI-FI MODULE ON GPIO38 AND GPIO39."},
    {T::Field, "WIFI_SSID", 0, "NETWORK", "WI-FI NETWORK NAME, UP TO 32 CHARACTERS."},
    {T::Field, "WIFI_PASSWORD", 0, "PASSWORD", "WI-FI PASSWORD, UP TO 63 CHARACTERS. EMPTY FOR AN OPEN NETWORK."},
    {T::Blank, nullptr, 0, nullptr, nullptr},
    {T::Tool, nullptr, tool(ui::ToolId::AtTerminal), "AT TERMINAL", "TYPE AT COMMANDS TO THE WI-FI MODULE. UP AND DOWN GIVE READY ONES."},
};

} // namespace setup::pages
