// SPDX-License-Identifier: MIT
// Блоки настроек и области ПЗУ во флеше RP2350.
//
// Место - конец области прошивки (2 МБ), сразу под банком инструментов. Прошивка
// кончается раньше, банк начинается выше: ни та, ни другая заливка сюда не
// пишет, и настройки их переживают.

#include "platform/config_flash.h"

#include <cstring>

#include "hardware/flash.h"
#include "hardware/sync.h"
#include "pico.h"

#include "machine/config/config_store.h"

#include "firmware_config.h"
#include "psram/psram_driver.h"

namespace {

constexpr uint32_t kPageBytes = machine::config::kStoreBlockBytes;
constexpr uint32_t kPages     = machine::config::kStoreBlockCount;

static_assert(kPageBytes == FLASH_SECTOR_SIZE, "the settings block is exactly one erase granule");
static_assert(platform::kRomSectorBytes == FLASH_SECTOR_SIZE, "ROM areas are written by erase granules");
static_assert(platform::kRomSlotBytes == SOUNDSINTH_ROM_SLOT_BYTES, "the ROM slot size agrees with the flash layout");

// Ниже банка на две гранулы.
constexpr uint32_t kBaseOffset = SOUNDSINTH_BANK_FLASH_OFFSET - kPages * kPageBytes;
static_assert(kBaseOffset % FLASH_SECTOR_SIZE == 0, "blocks are aligned to the granule");
// Области ПЗУ по порядку RomArea; оглавление - гранулой ниже нижней (ударные YM2608).
constexpr uint32_t kAreaOffset[platform::kRomAreas] = {SOUNDSINTH_DIVMMC_ROM_FLASH_OFFSET, SOUNDSINTH_ROM_SLOTS_FLASH_OFFSET,
                                                       SOUNDSINTH_ROM_SLOTS_FLASH_OFFSET + SOUNDSINTH_ROM_SLOT_BYTES, SOUNDSINTH_RHYTHM_ROM_FLASH_OFFSET};
constexpr uint32_t area_offset(platform::RomArea a) {
    return kAreaOffset[static_cast<uint32_t>(a)];
}
static_assert(area_offset(platform::RomArea::Divmmc) == SOUNDSINTH_DIVMMC_ROM_FLASH_OFFSET &&
                  area_offset(platform::RomArea::Slot1) == SOUNDSINTH_ROM_SLOTS_FLASH_OFFSET &&
                  area_offset(platform::RomArea::Slot2) == SOUNDSINTH_ROM_SLOTS_FLASH_OFFSET + SOUNDSINTH_ROM_SLOT_BYTES &&
                  area_offset(platform::RomArea::Rhythm) == SOUNDSINTH_RHYTHM_ROM_FLASH_OFFSET,
              "kAreaOffset follows the order of RomArea");
static_assert(SOUNDSINTH_ROM_INDEX_FLASH_OFFSET % FLASH_SECTOR_SIZE == 0 && SOUNDSINTH_RHYTHM_ROM_FLASH_OFFSET % FLASH_SECTOR_SIZE == 0 &&
                  SOUNDSINTH_DIVMMC_ROM_FLASH_OFFSET % FLASH_SECTOR_SIZE == 0 && SOUNDSINTH_ROM_SLOTS_FLASH_OFFSET % FLASH_SECTOR_SIZE == 0,
              "ROM areas are aligned to the granule");
static_assert(SOUNDSINTH_ROM_INDEX_FLASH_OFFSET + FLASH_SECTOR_SIZE <= SOUNDSINTH_RHYTHM_ROM_FLASH_OFFSET &&
                  SOUNDSINTH_RHYTHM_ROM_FLASH_OFFSET + platform::rom_area_bytes(platform::RomArea::Rhythm) <= SOUNDSINTH_DIVMMC_ROM_FLASH_OFFSET &&
                  SOUNDSINTH_DIVMMC_ROM_FLASH_OFFSET + platform::rom_area_bytes(platform::RomArea::Divmmc) <= SOUNDSINTH_ROM_SLOTS_FLASH_OFFSET,
              "the index, the rhythm ROM, the DivMMC ROM and the slots go up in this order");
static_assert(SOUNDSINTH_ROM_SLOTS_FLASH_OFFSET + platform::kRomSlots * SOUNDSINTH_ROM_SLOT_BYTES <= kBaseOffset, "the ROM slots are below the settings");

uint32_t offset_of(uint32_t slot) {
    return kBaseOffset + slot * kPageBytes;
}

// Пока идёт стирание, XIP недоступен: прерывания гасятся, а второе ядро на
// этом месте ещё не запущено. Дальше по флешу ходит только бутром, и код
// для этого он берёт из своего ПЗУ.
//
// После записи бутром окно флеша возвращает boot2, окно PSRAM - нет: ставим
// заново тем же таймингом.
// bytes - сколько программировать после стирания (кратно странице 256 Б),
// ноль - только стереть.
bool sector_write(uint32_t off, const uint8_t* data, uint32_t bytes = FLASH_SECTOR_SIZE) {
    uint32_t div = 0, rx = 0;
    rp2350::psram::psram_get_timing(div, rx); // тайминг с загрузки, его же обратно
    const uint32_t mask = save_and_disable_interrupts();
    flash_range_erase(off, FLASH_SECTOR_SIZE);
    if (bytes != 0) flash_range_program(off, data, bytes);
    restore_interrupts(mask);

    rp2350::psram::psram_init(div, rx);

    return std::memcmp(reinterpret_cast<const uint8_t*>(XIP_BASE + off), data, bytes) == 0;
}

} // namespace

uint32_t platform::config_flash_pages() {
    return kPages;
}

const uint8_t* platform::config_flash_view(uint32_t slot) {
    if (slot >= kPages) return nullptr;
    return reinterpret_cast<const uint8_t*>(XIP_BASE + offset_of(slot));
}

bool platform::config_flash_write(uint32_t slot, const uint8_t* page, uint32_t bytes) {
    if (slot >= kPages || page == nullptr || bytes != kPageBytes) return false;
    return sector_write(offset_of(slot), page);
}

// Области ПЗУ: та же запись, что у блоков настроек, и в то же окно загрузки.
const uint8_t* platform::rom_area_view(RomArea a) {
    if (a >= RomArea::Count) return nullptr;
    return reinterpret_cast<const uint8_t*>(XIP_BASE + area_offset(a));
}

bool platform::rom_area_write(RomArea a, uint32_t sector, const uint8_t* data) {
    if (a >= RomArea::Count || sector >= rom_area_bytes(a) / kRomSectorBytes || data == nullptr) return false;
    return sector_write(area_offset(a) + sector * kRomSectorBytes, data);
}

const uint8_t* platform::rom_index_view() {
    return reinterpret_cast<const uint8_t*>(XIP_BASE + SOUNDSINTH_ROM_INDEX_FLASH_OFFSET);
}

bool platform::rom_index_write(const uint8_t* index) {
    static_assert(platform::kRomIndexBytes == FLASH_PAGE_SIZE, "the index is one program page");
    alignas(4) uint8_t page[FLASH_PAGE_SIZE];
    std::memcpy(page, index, sizeof(page));
    return sector_write(SOUNDSINTH_ROM_INDEX_FLASH_OFFSET, page, FLASH_PAGE_SIZE);
}
