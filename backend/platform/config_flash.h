// SPDX-License-Identifier: MIT
#pragma once

// Два блока флеша под настройки: чтение и запись.
//
// Блоки лежат в последних гранулах первого мегабайта - ниже банка
// инструментов и выше прошивки. Туда не пишет ни заливка прошивки, ни
// заливка банка, поэтому настройки переживают оба обновления.
//
// Запись - только когда второе ядро и DMA стоят: при старте или на выходе
// из конфигуратора. Пока идёт стирание, XIP недоступен, и всё, что
// исполняется из флеша, встало бы. Из работающей машины это звать нельзя.

#include <cstdint>

namespace platform {

// Сколько блоков доступно. Ноль - платформа хранить настройки не умеет,
// остаётся то, что пришло с карты, и умолчания.
uint32_t config_flash_pages();

// Блок на чтение прямо по месту: копировать его незачем, на плате он и
// так виден как память. nullptr - номер вне диапазона.
const uint8_t* config_flash_view(uint32_t slot);

// Стереть гранулу и записать блок. false - не записалось.
bool config_flash_write(uint32_t slot, const uint8_t* page, uint32_t bytes);

// Области образов ПЗУ во флеше: пишутся гранулами по 4 КБ, только при
// загрузке, до второго ядра, как и блоки настроек. Годность области
// ведёт оглавление, платформа только хранит.
enum class RomArea : uint8_t { Divmmc, Slot1, Slot2, Rhythm, Count };
inline constexpr uint32_t kRomAreas       = static_cast<uint32_t>(RomArea::Count);
inline constexpr uint32_t kRomSectorBytes = 4096;
// Длины по порядку RomArea: ПЗУ DivMMC, два своих ПЗУ Пентагона, ударные
// YM2608.
inline constexpr uint32_t kRomSlots                = 2;
inline constexpr uint32_t kRomSlotBytes            = 65536;
inline constexpr uint32_t kRomAreaBytes[kRomAreas] = {8192, kRomSlotBytes, kRomSlotBytes, 8192};
constexpr uint32_t rom_area_bytes(RomArea a) {
    return kRomAreaBytes[static_cast<uint32_t>(a)];
}
// Область своего ПЗУ по номеру слота, 1..kRomSlots.
constexpr RomArea rom_slot_area(uint32_t slot) {
    return static_cast<RomArea>(static_cast<uint32_t>(RomArea::Slot1) + slot - 1u);
}
// Область на чтение по месту; nullptr - платформа не умеет.
const uint8_t* rom_area_view(RomArea a);
// Стереть и записать гранулу sector области a.
bool rom_area_write(RomArea a, uint32_t sector, const uint8_t* data);

// Оглавление областей: начало своей гранулы, kRomIndexBytes байт.
inline constexpr uint32_t kRomIndexBytes = 256;
const uint8_t* rom_index_view();
// Стереть гранулу оглавления и записать index (kRomIndexBytes).
bool rom_index_write(const uint8_t* index);

} // namespace platform
