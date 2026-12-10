// SPDX-License-Identifier: MIT
#include "player/config/rom_areas.h"

#include <cstring>

#include "platform/log.h"
#include "util/crc32.h"

#include "core/memory/psram_store.h"

namespace player::config {
namespace {

using platform::kRomAreas;
using platform::kRomSectorBytes;
using platform::rom_area_bytes;

// 'ROMI' младшим байтом вперёд.
constexpr uint32_t kRecordMagic = 0x494d4f52u;
// 'ROMS': зона подписана, загрузка её пишет.
constexpr uint32_t kStageMagic = 0x534d4f52u;

struct Record {
    uint32_t magic;
    uint32_t bytes;
    uint32_t crc;
    char name[kRomNameMax + 1];
};
static_assert(sizeof(Record) == 64, "the index record is frozen");
static_assert(sizeof(Record) * kRomAreas <= platform::kRomIndexBytes, "the index holds a record per area");

struct StageHead {
    uint32_t magic;
    uint32_t pending; // бит на область
    Record rec[kRomAreas];
};

constexpr uint32_t kStageHeadBytes = kRomSectorBytes;
static_assert(sizeof(StageHead) <= kStageHeadBytes, "the stage header fits its granule");

constexpr uint32_t stage_offset(RomArea a) {
    uint32_t at = kStageHeadBytes;
    for (uint32_t i = 0; i < static_cast<uint32_t>(a); ++i) {
        at += platform::kRomAreaBytes[i];
    }
    return at;
}
static_assert(stage_offset(RomArea::Count) <= soundsinth::memory::kRomStageBytes, "every area fits the PSRAM stage");

constexpr const char* kTitles[kRomAreas] = {"DivMMC ROM", "ROM slot 1", "ROM slot 2", "YM2608 rhythm ROM"};

uint8_t* s_stage = nullptr;

StageHead& head() {
    return *reinterpret_cast<StageHead*>(s_stage);
}

uint32_t idx(RomArea a) {
    return static_cast<uint32_t>(a);
}

const Record* record(RomArea a) {
    const uint8_t* const index = platform::rom_index_view();
    if (index == nullptr || a >= RomArea::Count) return nullptr;
    const auto* const r = reinterpret_cast<const Record*>(index) + idx(a);
    return r->magic == kRecordMagic && r->bytes == rom_area_bytes(a) ? r : nullptr;
}

void copy_name(char* dst, const char* src) {
    std::strncpy(dst, src, kRomNameMax);
    dst[kRomNameMax] = 0;
}

// Область a из зоны во флеш, гранула за гранулой через SRAM; переписываются
// только разошедшиеся. Затем запись оглавления.
bool apply_area(RomArea a, const Record& want, uint8_t* sector) {
    const uint8_t* const src = s_stage + stage_offset(a);
    if (util::crc32_update(util::kCrc32Init, src, rom_area_bytes(a)) != want.crc) {
        platform::debug_logf("boot: %s: the staged image is damaged, not written\n", kTitles[idx(a)]);
        return false;
    }
    const uint8_t* const flash = platform::rom_area_view(a);
    uint32_t written           = 0;
    bool ok                    = flash != nullptr;
    for (uint32_t s = 0; ok && s < rom_area_bytes(a) / kRomSectorBytes; ++s) {
        std::memcpy(sector, src + s * kRomSectorBytes, kRomSectorBytes);
        if (std::memcmp(sector, flash + s * kRomSectorBytes, kRomSectorBytes) == 0) continue;
        ok = platform::rom_area_write(a, s, sector);
        ++written;
    }
    if (ok) {
        std::memcpy(sector, platform::rom_index_view(), platform::kRomIndexBytes);
        std::memcpy(sector + idx(a) * sizeof(Record), &want, sizeof(Record));
        ok = platform::rom_index_write(sector);
    }
    platform::debug_logf("boot: %s: %s, sectors rewritten %u%s\n", kTitles[idx(a)], want.name, static_cast<unsigned>(written), ok ? "" : ", FAILED");
    return ok;
}

} // namespace

const char* rom_area_title(RomArea a) {
    return a < RomArea::Count ? kTitles[idx(a)] : "?";
}

const uint8_t* rom_image(RomArea a) {
    const Record* const r = record(a);
    if (r == nullptr) return nullptr;
    const uint8_t* const image = platform::rom_area_view(a);
    return util::crc32_update(util::kCrc32Init, image, r->bytes) == r->crc ? image : nullptr;
}

const char* rom_name(RomArea a) {
    const Record* const r = record(a);
    return r != nullptr && r->name[kRomNameMax] == 0 ? r->name : "";
}

void rom_stage_attach(uint8_t* zone) {
    s_stage = zone;
}

bool rom_stage_ready() {
    return s_stage != nullptr;
}

uint8_t* rom_stage_data(RomArea a) {
    return s_stage != nullptr && a < RomArea::Count ? s_stage + stage_offset(a) : nullptr;
}

void rom_stage_put(RomArea a, const char* name) {
    if (s_stage == nullptr || a >= RomArea::Count) return;
    Record& r = head().rec[idx(a)];
    r.magic   = kRecordMagic;
    r.bytes   = rom_area_bytes(a);
    r.crc     = util::crc32_update(util::kCrc32Init, rom_stage_data(a), r.bytes);
    copy_name(r.name, name);
    head().pending |= 1u << idx(a);
}

const char* rom_stage_name(RomArea a) {
    if (s_stage == nullptr || a >= RomArea::Count || (head().pending & (1u << idx(a))) == 0) return nullptr;
    return head().rec[idx(a)].name;
}

bool rom_stage_pending() {
    return s_stage != nullptr && head().pending != 0;
}

void rom_stage_commit() {
    if (rom_stage_pending()) head().magic = kStageMagic;
}

void rom_stage_drop() {
    if (s_stage == nullptr) return;
    head().magic   = 0;
    head().pending = 0;
}

void rom_stage_apply(uint8_t* sector) {
    if (s_stage == nullptr || head().magic != kStageMagic) return;
    const uint32_t pending = head().pending;
    // Подпись снимается до записи: отказ посреди не повторяется на каждой
    // загрузке.
    rom_stage_drop();
    for (uint32_t i = 0; i < kRomAreas; ++i) {
        if ((pending & (1u << i)) == 0) continue;
        const Record want = head().rec[i];
        apply_area(static_cast<RomArea>(i), want, sector);
    }
}

} // namespace player::config
