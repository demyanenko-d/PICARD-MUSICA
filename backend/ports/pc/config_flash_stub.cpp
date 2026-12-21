// SPDX-License-Identifier: MIT
// Блоки настроек на ПК - в памяти. Механизм проверяется целиком: выбор
// блока, чередование и переживание обрыва не зависят от того, флеш это
// или массив.

#include <cstring>

#include "platform/config_flash.h"

#include "machine/config/config_store.h"

namespace {

constexpr uint32_t kPages = machine::config::kStoreBlockCount;
constexpr uint32_t kBytes = machine::config::kStoreBlockBytes;

uint8_t s_page[kPages][kBytes];
bool s_ready = false;

void ensure() {
    if (s_ready) return;
    std::memset(s_page, 0xff, sizeof(s_page));
    s_ready = true;
}

} // namespace

uint32_t platform::config_flash_pages() {
    return kPages;
}

const uint8_t* platform::config_flash_view(uint32_t slot) {
    if (slot >= kPages) return nullptr;
    ensure();
    return s_page[slot];
}

bool platform::config_flash_write(uint32_t slot, const uint8_t* page, uint32_t bytes) {
    if (slot >= kPages || page == nullptr || bytes != kBytes) return false;
    ensure();
    std::memcpy(s_page[slot], page, bytes);
    return true;
}

// Области ПЗУ на ПК - в памяти, как блоки настроек; пустые - стёртый флеш.
namespace {
struct RomAreas {
    uint8_t area[platform::kRomAreas][platform::kRomSlotBytes];
    uint8_t index[platform::kRomIndexBytes];
};
RomAreas s_rom;
bool s_rom_ready = false;

RomAreas& rom_areas() {
    if (!s_rom_ready) {
        std::memset(&s_rom, 0xff, sizeof(s_rom));
        s_rom_ready = true;
    }
    return s_rom;
}
} // namespace

const uint8_t* platform::rom_area_view(RomArea a) {
    if (a >= RomArea::Count) return nullptr;
    return rom_areas().area[static_cast<uint32_t>(a)];
}

bool platform::rom_area_write(RomArea a, uint32_t sector, const uint8_t* data) {
    if (a >= RomArea::Count || sector >= rom_area_bytes(a) / kRomSectorBytes || data == nullptr) return false;
    std::memcpy(rom_areas().area[static_cast<uint32_t>(a)] + sector * kRomSectorBytes, data, kRomSectorBytes);
    return true;
}

const uint8_t* platform::rom_index_view() {
    return rom_areas().index;
}

bool platform::rom_index_write(const uint8_t* index) {
    std::memcpy(rom_areas().index, index, kRomIndexBytes);
    return true;
}
