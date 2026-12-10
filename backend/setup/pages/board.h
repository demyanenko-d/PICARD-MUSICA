// SPDX-License-Identifier: MIT
#pragma once

// Страница меню конфигуратора: BOARD - сведения о плате и USB, PSRAM и её
// проверка, журнал и его сохранение.

#include "setup/pages/menu_item.h"

namespace setup::pages {

inline constexpr MenuItemDesc kBoardItems[] = {
    SOUNDSINTH_BACK,
    {T::Tool, nullptr, tool(ui::ToolId::BoardInfo), "BOARD INFO", "FIRMWARE VERSION, CHIP, MEMORY."},
    {T::Tool, nullptr, tool(ui::ToolId::UsbInfo), "USB DEVICES", "CONNECTED USB DEVICES AND WHAT THEY ARE USED FOR."},
    {T::Tool, nullptr, tool(ui::ToolId::UsbHid), "USB HID TEST", "MICE, KEYBOARDS, GAMEPADS: WHAT THEY SEND. ENTER SAVES USB_HID.TXT TO THE CARD."},
    {T::Blank, nullptr, 0, nullptr, nullptr},
    {T::Field, "PSRAM_CLOCK", 0, "PSRAM MHZ", "150 IS FASTER, ABOVE THE CHIP RATING. CHECK IT WITH PSRAM TEST BELOW."},
    {T::Field, "PSRAM_RXDELAY", 0, "PSRAM READ DELAY", "WHEN THE PSRAM DATA IS TAKEN, IN 1.67 NS STEPS. AUTO: 4 AT 150, 3 AT 100."},
    {T::Tool, nullptr, tool(ui::ToolId::PsramTest), "PSRAM TEST", "FINDS THE PSRAM CLOCK AND READ DELAY, THEN TESTS THE WHOLE CHIP."},
    {T::Blank, nullptr, 0, nullptr, nullptr},
    {T::Field, "LOG", 0, "BOARD LOG", "ON: GPIO32 AT 115200 BAUD AND MEMORY. OFF: MEMORY ONLY."},
    {T::Tool, nullptr, tool(ui::ToolId::SaveLog), "SAVE LOG TO USB", "THE BOARD LOG TO A FILE ON THE USB DISK: SEND IT WITH THE PROBLEM."},
    {T::Tool, nullptr, tool(ui::ToolId::SaveLogCard), "SAVE LOG TO CARD", "THE BOARD LOG TO A FILE IN THE CARD ROOT."},
};

} // namespace setup::pages
