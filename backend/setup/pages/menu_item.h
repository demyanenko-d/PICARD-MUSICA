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
    Blank,   // пустая строка
    Field,   // поле страницы
    Submenu, // переход на экран; при заданном поле справа его значение
    KeyRow,  // строка таблицы: два поля подряд, клавиши 1 и 2
    Save,
    Exit,     // выход без сохранения
    Back,     // назад на экран выше, как ESC
    Header,   // шапка таблицы клавиш, не выбирается
    Tool,     // экран инструмента; номер ui::ToolId - в menu
    RomImage, // образ ПЗУ: диалог файла; platform::RomArea - в menu
    Preset,   // готовый набор в черновик; machine::config::Preset - в menu
};

// Вид экрана: список или таблица клавиш.
enum class MenuKind : uint8_t { List, KeyTable };

// Указатели первыми, байты в конце: 16 Б вместо 20. Конструктор - в порядке
// таблиц: тип, поле, экран, подпись, подсказка.
struct MenuItemDesc {
    const char* key; // имя поля; у KeyRow - первое из двух; nullptr - нет
    const char* label;
    const char* help; // до kMenuHelpMax знаков: переносом по словам обязан влезть в три строки по 30
    MenuItemType type;
    uint8_t menu; // экран перехода у Submenu, инструмент у Tool, область у RomImage, набор у Preset

    constexpr MenuItemDesc(MenuItemType t, const char* k, uint8_t m, const char* l, const char* h) : key(k), label(l), help(h), type(t), menu(m) {}
};

struct MenuDesc {
    const char* title;
    const MenuItemDesc* items;
    MenuKind kind;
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
inline constexpr MenuItemDesc kBackItem  = {MenuItemType::Back, nullptr, 0, "BACK [ESC]", kBackHelp};
inline constexpr MenuItemDesc kBlankItem = {MenuItemType::Blank, nullptr, 0, nullptr, nullptr};

} // namespace setup::pages