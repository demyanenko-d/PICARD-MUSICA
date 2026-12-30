// SPDX-License-Identifier: MIT
#pragma once

// Авторежим: команды строкой с порта журнала (UART0, приём на GPIO33),
// ответы - в журнал строками "remote: ...". Команды:
//   ping               ответ pong
//   key ИМЕНА [мс]     нажать клавиши ZX (через +, например CS+5) на мс (100)
//   type ТЕКСТ         набрать текст: буква и цифра - клавиша, заглавная - с CS
//   nmi, reset         NMI или сброс машины
//   nav                страница навигатора: заголовок, переменные ПЗУ,
//                      строки окна списка
//   bt                 поиск устройств Bluetooth, 20 с, найденное - в журнал
//   config, reboot     в конфигуратор (как Win+F12) и обратно (полный сброс)
// Только в конфигураторе - файлы на карте (sd) и флешке (usb):
//   fput ТОМ ПУТЬ РАЗМЕР   открыть временный ПУТЬ~
//   fb НОМЕР ДЛИНА CRC32   блок по порядку: после байта 0x06 платы (готова,
//                          он идёт мимо журнала) - ДЛИНА сырых байт (до
//                          kRemoteBlockBytes; CRC-32 стандартный - с
//                          финальной инверсией), ответ ok или bad; повтор
//                          прошлого номера - снова ok
//   fend CRC32             длина и CRC файла сошлись - ПУТЬ~ на место ПУТЬ
//   fdel ТОМ ПУТЬ, fls ТОМ КАТАЛОГ
//   fbaud БОД              скорость порта: ответ на прежней, переход - когда
//                          он ушёл; kBaudSilenceUs без строк - назад на
//                          kLogUartBaud
// Имена клавиш - как на машине: CS, SS, ENTER, SPACE, буквы, цифры.
// Состояние - в PSRAM; опрос из витка USB на Core1 без прерывания.

#include <cstdint>

namespace rp2350 {

// Память состояния: рабочий режим - только команды, конфигуратор - и файлы
// (объекты FatFs). Размеры сверяет static_assert в remote.cpp.
inline constexpr uint32_t kRemoteBytes      = 512;
inline constexpr uint32_t kRemoteFilesBytes = 4608;
// Блок fb: на 921600 бод 22 мс приёма на запись и ответ.
inline constexpr uint32_t kRemoteBlockBytes = 2048;

// Скорость порта журнала: переходник и захват на ПК.
inline constexpr uint32_t kLogUartBaud = 115200;

// До запуска Core1: mem - kRemoteBytes или, при files, kRemoteFilesBytes;
// nullptr - команд нет.
void remote_init(uint8_t* mem, bool files);
// Виток: приём байтов, отпускание клавиш по сроку, строка снимка.
void remote_poll();

} // namespace rp2350
