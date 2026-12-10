// SPDX-License-Identifier: MIT
#include "setup/tools/info_view.h"

#include <cstdio>
#include <cstring>

namespace setup::tools {

using namespace ui;

void tool_size_text(char* out, uint32_t cap, uint64_t bytes) {
    constexpr uint64_t kKb = 1024u;
    constexpr uint64_t kMb = kKb * 1024u;
    constexpr uint64_t kGb = kMb * 1024u;
    if (bytes >= 10u * kGb) {
        std::snprintf(out, cap, "%u GB", static_cast<unsigned>(bytes / kGb));
    } else if (bytes >= kGb) {
        const auto tenths = static_cast<unsigned>(bytes * 10u / kGb);
        std::snprintf(out, cap, "%u.%u GB", tenths / 10u, tenths % 10u);
    } else if (bytes >= kMb) {
        std::snprintf(out, cap, "%u MB", static_cast<unsigned>(bytes / kMb));
    } else if (bytes >= kKb) {
        std::snprintf(out, cap, "%u KB", static_cast<unsigned>(bytes / kKb));
    } else {
        std::snprintf(out, cap, "%u B", static_cast<unsigned>(bytes));
    }
}

namespace {

// Производители карт по полю MID: самые частые.
struct Maker {
    uint8_t id;
    const char* name;
};
constexpr Maker kMakers[] = {
    {0x01, "PANASONIC"}, {0x02, "TOSHIBA"},   {0x03, "SANDISK"},  {0x1b, "SAMSUNG"},   {0x1d, "ADATA"},   {0x27, "PHISON"},
    {0x28, "LEXAR"},     {0x31, "SIL.POWER"}, {0x41, "KINGSTON"}, {0x74, "TRANSCEND"}, {0x76, "PATRIOT"}, {0x82, "SONY"},
};

const char* maker_name(uint8_t id) {
    for (const Maker& m : kMakers) {
        if (m.id == id) return m.name;
    }
    return "";
}

} // namespace

void tool_render_card(ToolScreen& scr, uint32_t y, const CardFacts& card, const VolumeFacts& vol) {
    if (!card.present) {
        scr.put(y, "NO CARD", kToolAlert);
        return;
    }
    char size[16];
    tool_size_text(size, sizeof(size), static_cast<uint64_t>(card.sectors) * 512u);
    scr.row(y++, kToolInk, "TYPE", "%s", card.sdhc ? "SDHC/SDXC" : "SDSC");
    scr.row(y++, kToolInk, "SIZE", "%s", size);
    if (card.cid_valid) {
        const uint8_t* c = card.cid;
        scr.row(y++, kToolInk, "MAKER", "%02X %c%c %s", c[0], ascii_or_q(c[1]), ascii_or_q(c[2]), maker_name(c[0]));
        scr.row(y++, kToolInk, "NAME", "%c%c%c%c%c REV %u.%u", ascii_or_q(c[3]), ascii_or_q(c[4]), ascii_or_q(c[5]), ascii_or_q(c[6]), ascii_or_q(c[7]),
                c[8] >> 4, c[8] & 0x0fu);
        const unsigned year  = 2000u + static_cast<unsigned>(((c[13] & 0x0fu) << 4) | (c[14] >> 4));
        const unsigned month = c[14] & 0x0fu;
        scr.row(y++, kToolInk, "SERIAL", "%02X%02X%02X%02X %u-%02u", c[9], c[10], c[11], c[12], year, month);
    } else {
        scr.row(y++, kToolYellow, "CID", "NOT READ");
    }
    ++y;
    if (!vol.valid) {
        scr.put(y++, "FILE SYSTEM NOT FAT", kToolYellow);
    } else {
        scr.putf(y++, kToolInk, "FILE SYSTEM FAT%u", vol.fat_bits);
        scr.row(y++, kToolInk, "LABEL", "%s", vol.label);
        tool_size_text(size, sizeof(size), vol.cluster_bytes);
        scr.row(y++, kToolInk, "CLUSTER", "%s", size);
        if (vol.fsinfo_free == 0xffffffffu || vol.fsinfo_free > vol.clusters) {
            scr.row(y++, kToolYellow, "FREE", "UNKNOWN");
        } else {
            tool_size_text(size, sizeof(size), static_cast<uint64_t>(vol.fsinfo_free) * vol.cluster_bytes);
            scr.row(y++, kToolInk, "FREE", "%s", size);
        }
    }
    scr.hint("FREE SPACE IS FROM FSINFO;\nCHECK DISK SD-CARD RECOUNTS.");
}

void tool_render_board(ToolScreen& scr, const BoardFacts& b) {
    scr.clear();
    char size[16];
    uint32_t y = 0;
    scr.row(y++, kToolInk, "FIRMWARE", "%s", b.version);
    scr.row(y++, kToolInk, "CHIP", "RP2350 A%u", b.chip_revision);
    scr.row(y++, kToolInk, "CLOCK", "%u MHZ", static_cast<unsigned>(b.sys_hz / 1000000u));
    tool_size_text(size, sizeof(size), b.flash_bytes);
    scr.row(y++, kToolInk, "FLASH", "%s", size);
    scr.row(y++, kToolInk, "FLASH ID", "%06X", static_cast<unsigned>(b.flash_id));
    if (b.psram_bytes != 0) {
        tool_size_text(size, sizeof(size), b.psram_bytes);
        scr.row(y++, kToolInk, "PSRAM", "%s", size);
        scr.row(y++, kToolInk, "PSRAM CLOCK", "%u MHZ", static_cast<unsigned>(b.psram_sck_hz / 1000000u));
        scr.row(y++, kToolInk, "PSRAM DELAY", "%u", b.psram_rxdelay);
    } else {
        scr.row(y++, kToolYellow, "PSRAM", "NONE");
    }
    const unsigned s = static_cast<unsigned>(b.uptime_s);
    scr.row(y++, kToolInk, "UPTIME", "%u:%02u:%02u", s / 3600u, s / 60u % 60u, s % 60u);
}

void tool_render_usb(ToolScreen& scr, const platform::UsbDevice* dev, uint32_t count) {
    scr.clear();
    static const char* const kSpeed[] = {"FULL", "LOW", "HIGH"};
    // Имя роли - по номеру бита kUsbRole*.
    static const char* const kRole[] = {"KEYBOARD", "MOUSE", "GAMEPAD", "DISK", "HUB"};
    static_assert(platform::kUsbRoleKeyboard == 1u << 0 && platform::kUsbRoleMouse == 1u << 1 && platform::kUsbRoleGamepad == 1u << 2 &&
                      platform::kUsbRoleDisk == 1u << 3 && platform::kUsbRoleHub == 1u << (std::size(kRole) - 1u),
                  "kRole order differs from the kUsbRole* bits");
    constexpr uint32_t kIndent = 3; // отступ строки ролей
    if (count == 0) {
        scr.put(0, "NO USB DEVICES", kToolYellow);
    }
    uint32_t y = 0;
    for (uint32_t i = 0; i < count && y + 1u < kToolBodyLines; ++i) {
        const platform::UsbDevice& d = dev[i];
        scr.putf(y++, kToolInk, "%u  %04X:%04X  %s SPEED", d.addr, d.vid, d.pid, kSpeed[d.speed < std::size(kSpeed) ? d.speed : 0]);
        char roles[kToolTextCols + 1] = "   ";
        uint32_t n                    = kIndent;
        for (uint32_t r = 0; r < std::size(kRole); ++r) {
            if ((d.roles & (1u << r)) == 0) continue;
            n += static_cast<uint32_t>(std::snprintf(roles + n, sizeof(roles) - n, "%s%s", n > kIndent ? ", " : "", kRole[r]));
            if (n >= kToolTextCols) break;
        }
        if (d.roles == 0) std::snprintf(roles + kIndent, sizeof(roles) - kIndent, "NOT USED");
        scr.put(y++, roles, kToolCyan);
    }
    scr.hint("ADDRESS, VID:PID, SPEED AND\nWHAT THE BOARD USES IT FOR.");
}

} // namespace setup::tools