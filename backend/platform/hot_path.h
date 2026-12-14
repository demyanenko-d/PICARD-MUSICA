// SPDX-License-Identifier: MIT
#pragma once

// Пометка "держать в SRAM": флеш (XIP) и PSRAM на одной шине QMI, код из
// флеша ждёт, пока другое ядро читает сэмплы. В SRAM - рендер звука и
// обработка шины Z80 на Core1. Прошивка задаёт SOUNDSINTH_RP2350_HOT_PATH,
// на ПК макрос пустой.

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE && !SOUNDSINTH_RP2350_HOT_PATH
#error "firmware build without SOUNDSINTH_RP2350_HOT_PATH: the sound path would run from flash"
#endif

#if SOUNDSINTH_RP2350_HOT_PATH
#include "pico.h" // pico/platform.h напрямую не включается (#error), только через pico.h
#define SOUNDSINTH_HOT_PATH(func_name) __not_in_flash_func(func_name)
// Та же секция атрибутом перед типом - для Class::method вне класса, где
// SOUNDSINTH_HOT_PATH даёт невалидный синтаксис. section_name - суффикс
// .time_critical.
#define SOUNDSINTH_HOT_PATH_ATTR(section_name) __not_in_flash(section_name)
// Код окна сменного кода: в SRAM, только пока играет трек, которому он
// нужен. section_name - суффикс .hotswap; новый суффикс добавляется в
// OVERLAY section_extra_post_text.incl.
#define SOUNDSINTH_HOT_SWAP(section_name) __attribute__((section(".hotswap." section_name)))
#else
#define SOUNDSINTH_HOT_PATH(func_name) func_name
#define SOUNDSINTH_HOT_PATH_ATTR(section_name)
#define SOUNDSINTH_HOT_SWAP(section_name)
#endif
