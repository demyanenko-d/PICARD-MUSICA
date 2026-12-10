// SPDX-License-Identifier: MIT
#pragma once

// Страница меню конфигуратора: MACHINE - дисковая система и её ПЗУ, ПЗУ
// машины и слоты, сброс. Всё, что зависит от DISKSYS, - здесь.

#include "setup/pages/menu_item.h"

namespace setup::pages {

inline constexpr MenuItemDesc kMachineItems[] = {
    SOUNDSINTH_BACK,
    {T::Field, "DISKSYS", 0, "DISK SYSTEM", "DIVMMC NEEDS DIVMMC ROM BELOW. TRDOS: DISK IMAGES. EXT BDI: WITH THE MACHINE BETA DISK."},
    {T::RomImage, nullptr, rom_area(platform::RomArea::Divmmc), "DIVMMC ROM", "8 KB DIVMMC ROM, ESXDOS FOR EXAMPLE. DIVMMC IS OFF WITHOUT IT."},
    {T::Blank, nullptr, 0, nullptr, nullptr},
    {T::Field, "ROM", 0, "MACHINE ROM", "BOARD: MACHINE ROM. SLOT: PENTAGON ROM ON THE BOARD. NOT WITH DIVMMC."},
    {T::RomImage, nullptr, rom_area(platform::RomArea::Slot1), "SLOT 1", "64 KB PENTAGON ROM FOR MACHINE ROM SLOT 1. FLASHED TO THE BOARD ON SAVE."},
    {T::RomImage, nullptr, rom_area(platform::RomArea::Slot2), "SLOT 2", "64 KB PENTAGON ROM FOR MACHINE ROM SLOT 2. FLASHED TO THE BOARD ON SAVE."},
    {T::Blank, nullptr, 0, nullptr, nullptr},
    {T::Field, "RESET_SIGNAL", 0, "RESET SIGNAL", "THE BOARD MAY RESET THE MACHINE. ALWAYS ON WITH DIVMMC."},
};

} // namespace setup::pages
