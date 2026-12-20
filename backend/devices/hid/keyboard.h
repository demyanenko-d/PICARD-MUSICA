// SPDX-License-Identifier: MIT
#pragma once

// Клавиатура ZX на порту 0xFE.
//
// Ответ зависит от старшей половины адреса: каждый её нулевой разряд
// выбирает полустроку, и процессор читает И по всем выбранным. Поэтому
// ответы лежат страницей на 256 байт - по одному на каждое сочетание, - а
// цикл шины только берёт байт по адресу.
//
// Полустроки и разряды - как у машины:
//
//   A8   CAPS SHIFT  Z  X  C  V
//   A9   A  S  D  F  G
//   A10  Q  W  E  R  T
//   A11  1  2  3  4  5
//   A12  0  9  8  7  6
//   A13  P  O  I  U  Y
//   A14  ENTER  L  K  J  H
//   A15  SPACE  SYM SHIFT  M  N  B
//
// Разряд 0 - первая клавиша строки. Ноль значит нажата.

#include <cstdint>

namespace devices::hid {

inline constexpr uint8_t kKeyboardPort       = 0xfe;
inline constexpr uint8_t kKeyboardRows       = 8;
inline constexpr uint8_t kKeyboardKeysPerRow = 5;

// Разряды 5..7 ответа: 5 не используется, 6 - вход магнитофона, 7 не
// используется. Магнитофона нет, поэтому все три единицы.
inline constexpr uint8_t kKeyboardIdleMask = 0xe0;
// Разряды клавиш строки.
inline constexpr uint8_t kKeyboardKeyMask = 0x1fu;
static_assert((kKeyboardKeyMask | kKeyboardIdleMask) == 0xff && (kKeyboardKeyMask & kKeyboardIdleMask) == 0, "a row is keys and idle bits");

// Состояние матрицы: разряды 0..4 каждой строки, ноль - нажата.
void keyboard_reset();
void keyboard_set_key(uint8_t row, uint8_t key, bool pressed);
void keyboard_set_rows(const uint8_t (&rows)[kKeyboardRows]);

// Клавиши от геймпада в гнезде, отдельным слоем: складываются с клавиатурой
// USB, отпускание на одном не гасит другой. Разряд на клавишу строки,
// единица - нажата. Порт занимается, пока нажата хоть одна, и без
// клавиатуры USB.
inline constexpr uint8_t kKeyboardPadSources = 2;
void keyboard_set_pad_rows(uint8_t slot, const uint8_t (&pressed)[kKeyboardRows]);
// Клавиши от команд порта журнала (авторежим), свой слой как у геймпада:
// держит порт и без клавиатуры USB. Разряд на клавишу строки, единица -
// нажата. Зовётся из того же цикла, что и USB (Core1).
void keyboard_set_remote_rows(const uint8_t (&pressed)[kKeyboardRows]);

// Страница ответов, 256 байт, выровнена на 256. Пересчитывается при каждой
// смене состояния, читать её можно в любой момент.
const uint8_t* keyboard_page();

// Клавиатура USB подключена или снята. Порт занимается только под нажатой
// клавишей: на машине со своей клавиатурой порт ведёт ULA.
void keyboard_attach();
void keyboard_detach();

} // namespace devices::hid
