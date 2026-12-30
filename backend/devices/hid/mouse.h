// SPDX-License-Identifier: MIT
#pragma once

// Мышь Kempston: три порта с общим младшим байтом 0xDF, различает их
// старшая половина адреса.
//
//   0xFADF  кнопки
//   0xFBDF  X
//   0xFFDF  Y
//
// Поэтому ответы лежат страницей на 256 байт: у порта 0xDF байт выбирает
// старший байт адреса. Остальные его сочетания отвечают 0xFF - как
// неподведённая шина.
//
// Координаты - свободно бегущие восьмиразрядные счётчики, чтение их не
// меняет: программа сама следит за переполнением. Y растёт вверх.
//
// В порте кнопок младшая половина - кнопки, старшая - четырёхразрядный
// счётчик колеса, шаг на щелчок. Разряд 3 не занят.

#include <cstdint>

namespace devices::hid {

inline constexpr uint8_t kMousePort      = 0xdf;
inline constexpr uint8_t kMouseHiButtons = 0xfa;
inline constexpr uint8_t kMouseHiX       = 0xfb;
inline constexpr uint8_t kMouseHiY       = 0xff;

// Ноль - нажата.
inline constexpr uint8_t kMouseButtonLeft   = 0x01;
inline constexpr uint8_t kMouseButtonRight  = 0x02;
inline constexpr uint8_t kMouseButtonMiddle = 0x04;
inline constexpr uint8_t kMouseButtonsIdle  = 0xff;
inline constexpr uint8_t kMouseWheelMask    = 0xf0;
inline constexpr uint8_t kMouseWheelStep    = 0x10;

void mouse_reset();
// Приращение счётчиков координат порта, по модулю 256.
void mouse_move(int8_t dx, int8_t dy);
// Кнопки мыши source (интерфейс USB): разряды kMouseButton*, ноль - нажата.
// Порт видит нажатое у любой: отчёт второй мыши не отпускает кнопку первой.
inline constexpr uint8_t kMouseSources = 12;
void mouse_set_buttons(uint8_t mask, uint8_t source = 0);
// Кнопки от геймпадов, единица - нажата: складываются с кнопками мыши USB.
void mouse_set_pad_buttons(uint8_t pressed);
// Щелчки колеса, счётчик переполняется.
void mouse_wheel(int8_t clicks);

// Страница ответов, 256 байт, выровнена на 256. Пересчитывается при каждой
// смене состояния, читать её можно в любой момент.
const uint8_t* mouse_page();

void mouse_attach();
void mouse_detach();
// Порт мыши отвечает платой (мышь подключена или настройка USB_MOUSE).
bool mouse_port_held();
// Настройка USB_MOUSE (в конфигураторе - всегда): без неё порт не берёт ни
// мышь USB, ни мышь от геймпада - у машины может быть своя мышь Kempston. С
// ней порт за платой и без мыши: кнопки отпущены, координаты стоят.
void mouse_set_allowed(bool on);
bool mouse_allowed();

} // namespace devices::hid
