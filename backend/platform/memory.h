// SPDX-License-Identifier: MIT
#pragma once

// Память платформы под структуры ядра.

#include <cstddef>
#include <cstdint>

namespace platform {

// Память резидентной арены трека, выровненная на
// soundsinth::memory::kArenaBaseAlign. ПК - malloc/free; плата - статический
// пул прошивки, один раз за работу, второй запрос - panic.
uint8_t* resident_storage_acquire(size_t bytes);
void resident_storage_release(uint8_t* storage);

// Окно сменного кода - верх пула арены: код, нужный одному виду трека,
// хранится во флеше, а исполняется из окна. Вместе ядра Z80 и 68000,
// обвязка YM2151 и чип SID не играют, поэтому делят один адрес. hot_code_load копирует
// код в окно; звать после сноса прошлого трека и до первого вызова этого
// кода. ПК - пустышка.
enum class HotCode : uint8_t { Z80, Opm, M68k, Sid };
void hot_code_load(HotCode which);

// PSRAM. На плате за ней стоит не куча, а адресное пространство PSRAM через
// QMI XIP: указатель не двигается, содержимым управляет PsramStore.
// ПК: malloc(total_bytes) / free().
// Плата: total_bytes игнорируется, возвращается фиксированный адрес XIP,
// psram_base_release() ничего не делает - QMI настроен один раз при старте.
uint8_t* psram_base_acquire(size_t total_bytes);
void psram_base_release(uint8_t* base);

// Адрес для записи участка PSRAM целиком, пока его никто не читает (новая
// страница сэмпла). Плата: строки участка выброшены из кэша XIP, адрес -
// алиас без кэша: запись мимо кэша вдвое быстрее (плата: 44.7 МБ/с против
// 22.7), а старая изменённая строка не затрёт её при вытеснении. Писать
// выровненными 32-битными словами. p и bytes - любые: строки кэша, которых
// участок касается, выбрасываются целиком. ПК - p.
using WriteAliasFn = uint8_t* (*)(uint8_t* p, size_t bytes);
uint8_t* psram_write_alias(uint8_t* p, size_t bytes);

} // namespace platform
