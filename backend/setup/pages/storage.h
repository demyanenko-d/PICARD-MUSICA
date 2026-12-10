// SPDX-License-Identifier: MIT
#pragma once

// Страница меню конфигуратора: STORAGE - носители карт DivMMC и
// Z-Controller; под ними проверки карты и флешки, ниже тест скорости карты и
// её частота.

#include "setup/pages/menu_item.h"

namespace setup::pages {

inline constexpr MenuItemDesc kStorageItems[] = {
    SOUNDSINTH_BACK,
    {T::Field, "DIVMMC_CARD1", 0, "DIVMMC CARD 1", "MEDIA OF THE CARD ON PORTS E7H/EBH. NONE: NO CARD. DIVMMC NEEDS A CARD."},
    {T::Field, "DIVMMC_CARD2", 0, "DIVMMC CARD 2", "SECOND CARD ON THE SAME PORTS, BIT 1 OF E7H. NONE: NO CARD."},
    {T::Field, "ZCONTROLLER", 0, "Z-CONTROLLER", "Z-CONTROLLER ON PORTS 57H/77H. NONE IF YOUR OWN ANSWERS THERE."},
    {T::Blank, nullptr, 0, nullptr, nullptr},
    {T::Tool, nullptr, tool(ui::ToolId::CardInfo), "CARD INFO", "TESTS THE CARD STEP BY STEP INTO THE BOARD LOG, THEN SHOWS MAKER, SIZE, FILE SYSTEM."},
    {T::Tool, nullptr, tool(ui::ToolId::CardCheck), "CHECK DISK SD-CARD", "COUNTS FREE SPACE ON THE SD CARD AND FIXES FSINFO. CHECKS BOTH FAT COPIES."},
    {T::Tool, nullptr, tool(ui::ToolId::UsbCheck), "CHECK DISK USB FLASH", "THE SAME FOR THE USB FLASH DRIVE."},
    {T::Blank, nullptr, 0, nullptr, nullptr},
    {T::Tool, nullptr, tool(ui::ToolId::CardSpeed), "CARD SPEED TEST", "READS THE CARD AT EVERY CLOCK AND COUNTS ERRORS. WRITES NOTHING."},
    {T::Field, "SD_SPEED", 0, "SD CARD MHZ", "ABOVE 25 THE CARD NEEDS HIGH SPEED. CARD SPEED TEST FINDS THE CLOCK."},
};

} // namespace setup::pages
