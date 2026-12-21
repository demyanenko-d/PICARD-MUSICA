// SPDX-License-Identifier: MIT
#pragma once

// Поля настроек глазами конфигуратора.
//
// Поле - номер в общем ряду: ключи таблицы файла настроек, затем привязки
// клавиш джойстика, затем строки. Меню платы правит настройки через этот
// ряд, поэтому новый ключ таблицы становится полем сам.
//
// Страница конфигуратора - 8 КБ ОЗУ DivMMC: машина видит её на 0x2000,
// плата - как свой массив. В ней экран-терминал и экран инструмента.

#include <cstdint>

#include "machine/config/config.h"
#include "machine/config/config_fields.h"

namespace machine::config {

inline constexpr uint32_t kConfigPageBytes = 8192;

// Как поле правится: число - стрелками в окне, перечисление - выбором из
// списка, клавиша - нажатием на USB, текст - вводом строки, флаг -
// переключением. Числа читает ПЗУ из страницы; 4 - снятый выбор файла,
// номера не сдвигаются.
enum class PageKind : uint8_t { Number = 0, Choice = 1, Key = 2, Text = 3, Flag = 5 };

inline constexpr uint8_t kNoField = 0xff;

// Маска доступных полей: бит на поле, единица - поле правится. Недоступное
// меню показывает, но не даёт выбрать.
uint64_t settings_active_mask(const Settings& s);
inline constexpr uint32_t kActiveMaskBits = 64; // разрядов в маске: полей с номером не больше

struct PageFieldInfo {
    const char* name;
    Kind kind;
    PageKind page_kind;
    uint8_t min;
    uint8_t max; // у строки - знаков
    bool secret; // строка-пароль: значение не показывается
};
PageFieldInfo config_field_info(uint32_t i);
// Значение поля; у строки - её длина.
uint8_t config_field_value(const Settings& s, uint32_t i);
// Строку не трогает: её пишут через config_field_text.
void config_field_set(Settings& s, uint32_t i, uint8_t v);
// Буфер строкового поля, nullptr - поле не строковое.
char* config_field_text(Settings& s, uint32_t i);
const char* config_field_text(const Settings& s, uint32_t i);
// Номер поля по имени ключа, kNoField - нет такого.
uint8_t config_field_by_name(const char* name);
// Имя значения n вида kind; у ПЗУ вместо SLOT1 и SLOT2 - имя файла области.
// divmmc_rom - ПЗУ DivMMC во флеше годно (rom_image: CRC 8 КБ, вызывающий
// считает раз и держит).
const char* config_choice_name(Kind kind, uint32_t n, bool divmmc_rom);
// Значение можно выбрать: DISKSYS=DIVMMC - только с записанным или
// выбранным к записи ПЗУ DivMMC.
bool config_choice_allowed(Kind kind, uint8_t value, bool divmmc_rom);

} // namespace machine::config
