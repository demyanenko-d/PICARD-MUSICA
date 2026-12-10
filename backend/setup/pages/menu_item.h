// SPDX-License-Identifier: MIT
#pragma once

// Пункт и экран меню конфигуратора, номера экранов. Страницы - по файлу в
// pages/.

#include <cstdint>
#include <iterator>

#include "platform/config_flash.h"
#include "setup/ui/term_draw.h"
#include "setup/ui/tool_screen.h"

namespace setup::pages {

// Вид пункта.
enum class MenuItemType : uint8_t {
    Blank    = 0, // пустая строка
    Field    = 1, // поле страницы
    Submenu  = 2, // переход на экран; при заданном поле справа его значение
    KeyRow   = 3, // строка таблицы: два поля подряд, клавиши 1 и 2
    Save     = 4,
    Exit     = 5,  // выход без сохранения
    Back     = 6,  // назад на экран выше, как ESC
    Header   = 7,  // шапка таблицы клавиш, не выбирается
    Tool     = 8,  // экран инструмента; номер ui::ToolId - в menu
    RomImage = 9,  // образ ПЗУ: диалог файла; platform::RomArea - в menu
    Preset   = 10, // готовый набор в черновик; player::config::Preset - в menu
};

// Вид экрана: список или таблица клавиш.
enum class MenuKind : uint8_t { List = 0, KeyTable = 1 };

struct MenuItemDesc {
    MenuItemType type;
    const char* key; // имя поля; у KeyRow - первое из двух; nullptr - нет
    uint8_t menu;    // экран перехода у Submenu, инструмент у Tool, область у RomImage, набор у Preset
    const char* label;
    const char* help; // до kMenuHelpMax знаков: переносом по словам обязан влезть в три строки по 30
};

struct MenuDesc {
    const char* title;
    MenuKind kind;
    const MenuItemDesc* items;
    uint8_t count;
};

inline constexpr uint32_t kMenuHelpMax  = 90;
inline constexpr uint32_t kMenuLabelMax = 22;
static_assert(kMenuHelpMax <= ui::kHelpRows * ui::kInner, "the help must fit its rows");
// Строк списка на экране.
inline constexpr uint32_t kMenuRowsMax = ui::kListRows;
// Строк над пунктами: на главном экране пустая, на подменю - имя, черта и
// пустая.
inline constexpr uint32_t kMenuMainTop = 1;
inline constexpr uint32_t kMenuSubTop  = 3;

// Номера экранов.
inline constexpr uint8_t kMenuMain     = 0;
inline constexpr uint8_t kMenuMachine  = 1;
inline constexpr uint8_t kMenuStorage  = 2;
inline constexpr uint8_t kMenuSound    = 3;
inline constexpr uint8_t kMenuPlayer   = 4;
inline constexpr uint8_t kMenuKeyboard = 5;
inline constexpr uint8_t kMenuKeyJoy   = 6;
inline constexpr uint8_t kMenuMouse    = 7;
inline constexpr uint8_t kMenuGamepad  = 8;
inline constexpr uint8_t kMenuWifi     = 9;
inline constexpr uint8_t kMenuBoard    = 10;
inline constexpr uint8_t kMenuPresets  = 11;

// Таблицы экранов.
using T = MenuItemType;

inline constexpr uint8_t tool(ui::ToolId t) {
    return static_cast<uint8_t>(t);
}

// Образ ПЗУ у пункта RomImage: файл выбирается диалогом с карты или флешки и
// прошивается в плату на SAVE.
inline constexpr uint8_t rom_area(platform::RomArea a) {
    return static_cast<uint8_t>(a);
}

inline constexpr const char* kBackHelp = "BACK TO THE PREVIOUS SCREEN. ESC DOES THE SAME.";
// Первые строки каждого подменю: назад и пустая.
// clang-format off
#define SOUNDSINTH_BACK {T::Back, nullptr, 0, "BACK [ESC]", kBackHelp}, {T::Blank, nullptr, 0, nullptr, nullptr}
// clang-format on

} // namespace setup::pages