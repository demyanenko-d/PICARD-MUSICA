// SPDX-License-Identifier: MIT
#pragma once

// Страница меню конфигуратора: PRESETS - готовые наборы устройств платы.
// Выбор правит черновик и возвращает на главный экран, записывает SAVE.

#include "machine/config/config.h"
#include "setup/pages/menu_item.h"

namespace setup::pages {

inline constexpr uint8_t preset(machine::config::Preset p) {
    return static_cast<uint8_t>(p);
}

inline constexpr MenuItemDesc kPresetItems[] = {
    kBackItem,
    kBlankItem,
    {T::Preset, nullptr, preset(machine::config::Preset::MusicaOnly), "MUSICA ONLY",
     "AS A NEW BOARD: GS, DISKS, CARDS, KEYBOARD, MOUSE, GAMEPAD, WI-FI AND CHIPS OFF."},
    {T::Preset, nullptr, preset(machine::config::Preset::DivMmc), "DIVMMC", "DIVMMC ON SD CARD 1, RESET SIGNAL, USB KEYBOARD, MOUSE AND GAMEPAD."},
    {T::Preset, nullptr, preset(machine::config::Preset::TrDos), "TR-DOS", "BETA DISK WITH DISK IMAGES, RESET SIGNAL, USB KEYBOARD, MOUSE AND GAMEPAD."},
};

} // namespace setup::pages
