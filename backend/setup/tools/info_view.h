// SPDX-License-Identifier: MIT
#pragma once

// Экраны TOOLS сведений по готовым числам: карта, плата, устройства USB.
// Вывод без носителя - его можно рисовать и на ПК.

#include <cstdint>

#include "platform/usb_host.h"

#include "setup/ui/tool_screen.h"

namespace setup::tools {

// --- Сведения ---

// Ёмкость в байтах коротко: 512 B, 512 KB, 900 MB, 7.4 GB, 29 GB.
void tool_size_text(char* out, uint32_t cap, uint64_t bytes);

struct CardFacts {
    bool present;
    bool sdhc;
    uint32_t sectors;
    bool cid_valid;
    uint8_t cid[16];
};

// Сведения о файловой системе носителя: из загрузочного сектора и FSINFO.
struct VolumeFacts {
    bool valid;
    uint8_t fat_bits; // 12, 16, 32
    uint32_t cluster_bytes;
    uint32_t clusters;
    uint32_t fsinfo_free; // 0xffffffff - неизвестно
    char label[12];
};

// Сведения карты и тома со строки y и подсказка; экран не чистит.
void tool_render_card(ui::ToolScreen& scr, uint32_t y, const CardFacts& card, const VolumeFacts& vol);

struct BoardFacts {
    const char* version;
    uint8_t chip_revision;
    uint32_t sys_hz;
    uint32_t flash_bytes;
    uint32_t flash_id;
    uint32_t psram_bytes;
    uint32_t psram_sck_hz;
    uint8_t psram_rxdelay;
    uint32_t uptime_s;
};

void tool_render_board(ui::ToolScreen& scr, const BoardFacts& b);

void tool_render_usb(ui::ToolScreen& scr, const platform::UsbDevice* dev, uint32_t count);

} // namespace setup::tools