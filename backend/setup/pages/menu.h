// SPDX-License-Identifier: MIT
#pragma once

// Дерево меню конфигуратора на плате: какие поля страницы на каком экране, под
// какой надписью и с какой подсказкой.
//
// Поля называются именами ключей файла настроек: таблица ключей остаётся
// одной, меню только раскладывает её по экранам. Ключ без пункта меню
// конфигуратор не покажет - это проверяет тест.

#include <iterator>

#include "setup/pages/main.h"
#include "setup/pages/machine.h"
#include "setup/pages/storage.h"
#include "setup/pages/sound.h"
#include "setup/pages/keyboard.h"
#include "setup/pages/mouse.h"
#include "setup/pages/gamepad.h"
#include "setup/pages/wifi.h"
#include "setup/pages/board.h"
#include "setup/pages/presets.h"

namespace setup::pages {

#define SOUNDSINTH_MENU(title, kind, items) {title, items, kind, static_cast<uint8_t>(std::size(items))}

inline constexpr MenuDesc kMenus[] = {
    SOUNDSINTH_MENU("SETUP", MenuKind::List, kMainItems),
    SOUNDSINTH_MENU("MACHINE", MenuKind::List, kMachineItems),
    SOUNDSINTH_MENU("STORAGE", MenuKind::List, kStorageItems),
    SOUNDSINTH_MENU("SOUND", MenuKind::List, kSoundItems),
    SOUNDSINTH_MENU("PLAYER", MenuKind::List, kPlayerItems),
    SOUNDSINTH_MENU("KEYBOARD", MenuKind::List, kKeyboardItems),
    SOUNDSINTH_MENU("KEYBOARD JOYSTICK (WIN+F2)", MenuKind::KeyTable, kKeyJoyItems),
    SOUNDSINTH_MENU("MOUSE", MenuKind::List, kMouseItems),
    SOUNDSINTH_MENU("GAMEPAD", MenuKind::List, kGamepadItems),
    SOUNDSINTH_MENU("WI-FI", MenuKind::List, kWifiItems),
    SOUNDSINTH_MENU("BOARD", MenuKind::List, kBoardItems),
    SOUNDSINTH_MENU("PRESETS", MenuKind::List, kPresetItems),
};

#undef SOUNDSINTH_MENU

inline constexpr uint32_t kMenuCount = std::size(kMenus);

// Номер экрана - его место в kMenus.
inline constexpr bool menu_at(uint8_t n, const MenuItemDesc* items) {
    return kMenus[n].items == items;
}
static_assert(menu_at(kMenuMain, kMainItems) && menu_at(kMenuMachine, kMachineItems) && menu_at(kMenuStorage, kStorageItems) &&
                  menu_at(kMenuSound, kSoundItems) && menu_at(kMenuPlayer, kPlayerItems) && menu_at(kMenuKeyboard, kKeyboardItems) &&
                  menu_at(kMenuKeyJoy, kKeyJoyItems) && menu_at(kMenuMouse, kMouseItems) && menu_at(kMenuGamepad, kGamepadItems) &&
                  menu_at(kMenuWifi, kWifiItems) && menu_at(kMenuBoard, kBoardItems) && menu_at(kMenuPresets, kPresetItems) && kMenuPresets + 1u == kMenuCount,
              "kMenus order differs from the kMenu* screen numbers");

// Пунктов в самом длинном меню.
inline constexpr uint32_t kMenuItemsMax = [] {
    uint32_t n = 0;
    for (const MenuDesc& m : kMenus)
        n = m.count > n ? m.count : n;
    return n;
}();

} // namespace setup::pages