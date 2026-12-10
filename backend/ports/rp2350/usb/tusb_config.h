// SPDX-License-Identifier: MIT
#pragma once

// Секции pico-sdk нужны самой TinyUSB: с 0.21.0 порт RP2 объявляет
// TU_ATTR_FAST_FUNC через __not_in_flash, а его заголовки сама она не
// включает. Настройка читается до tusb_mcu.h, поэтому место здесь.
#include "pico/platform/sections.h"

// TinyUSB: только хост, встроенный контроллер RP2350. Каналов DMA не берёт:
// драйвер копирует байты в память USB своим memcpy.
//
// OPT_OS_PICO запирает очередь событий PRIMASK на каждом витке tuh_task() и
// гасит шинные прерывания; чтение порта идёт без /WAIT: пропущенный цикл -
// мусор на шине. OPT_OS_NONE запирает только прерывание USB.
// Значение задаёт сборка (TINYUSB_OPT_OS), здесь только проверка. Стек
// крутится в цикле ядра шины; с Core0 его не трогать.
#if CFG_TUSB_OS != OPT_OS_NONE
#error "TinyUSB: OPT_OS_NONE required - otherwise the stack masks bus interrupts (TINYUSB_OPT_OS in CMakeLists)"
#endif

#define CFG_TUSB_DEBUG 0

// Отказ проверки TU_ASSERT. Умолчание TinyUSB - BKPT #0 при включённой
// отладке ядра (DHCSR.C_DEBUGEN), а после прошивки по SWD она остаётся
// включённой: первая же проверка останавливает Core1, а с ним шину. Здесь
// только счёт и адрес вызова.
#define CFG_TUSB_DEBUG_BREAKPOINT soundsinth_tu_assert

#define CFG_TUH_ENABLED     1
#define CFG_TUD_ENABLED     0
#define CFG_TUH_RPI_PIO_USB 0 // встроенный контроллер, не битбанг на PIO
#define CFG_TUH_MAX_SPEED   OPT_MODE_FULL_SPEED

// Концентратор: у платы один порт, а устройств просят четыре - клавиатура,
// мышь, джойстик, флешка. Без него в разъём входит ровно одно. Второй - за
// KVM-переключателем или клавиатурой с проходным USB.
#define CFG_TUH_HUB        2
#define CFG_TUH_DEVICE_MAX 5 // адреса концентраторов - сверх CFG_TUH_DEVICE_MAX

// Записи точек хоста (запись 0 - адрес 0): EP0 каждого устройства и все
// точки его интерфейсов. 16 по умолчанию не хватает: два концентратора (4),
// клавиатура (3), флешка (3), приёмник клавиатуры с мышью (4) - геймпаду
// осталась одна запись из трёх. 32 - 384 Б.
#define CFG_TUH_RPI_EP_POOL 32

// Места занимают и интерфейсы, которые плата не берёт (вендорские,
// Consumer): игровой мыши рядом с приёмником Unifying шести не хватает.
#define CFG_TUH_HID              8
#define CFG_TUH_HID_EPIN_BUFSIZE 64
// Отчётов OUT по прерывающей точке не шлём (tuh_hid_send_report не
// зовётся): буфер в байт. Для таких отчётов нужно 64.
#define CFG_TUH_HID_EPOUT_BUFSIZE 1

#define CFG_TUH_MSC    1
#define CFG_TUH_CDC    0
#define CFG_TUH_VENDOR 0

// Дескрипторы устройства целиком: у флешек с несколькими интерфейсами
// умолчания в 256 байт не всегда хватает.
#define CFG_TUH_ENUMERATION_BUFSIZE 512
