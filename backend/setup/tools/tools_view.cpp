// SPDX-License-Identifier: MIT
#include "setup/tools/tools_view.h"

#include "player/config/config_fields.h"

namespace setup::tools {

using namespace ui;

namespace storage = devices::storage;
namespace {

using player::config::kPsramClockCount;
using player::config::kPsramClockNames;
using player::config::kSdSpeedCount;
using player::config::kSdSpeedNames;

constexpr uint32_t kHint = kToolBodyLines;

void put_size(ToolScreen& scr, uint32_t line, uint8_t attr, const char* label, uint64_t bytes, const char* tail = "") {
    char size[16];
    tool_size_text(size, sizeof(size), bytes);
    scr.row(line, attr, label, "%s%s", size, tail);
}

} // namespace

void tool_render_check(ToolScreen& scr, const CheckView& k) {
    const char* const what = k.usb ? "USB DISK" : "CARD";
    scr.clear();
    if (k.phase == CheckPhase::Failed) {
        if (!k.present) {
            scr.putf(0, kToolAlert, "NO %s", what);
        } else {
            scr.putf(0, kToolAlert, "NO FAT ON THE %s", what);
        }
        return;
    }
    const storage::FatVolume& v = k.vol;
    scr.row(0, kToolInk, "VOLUME", "FAT%u %s", v.fat_bits, v.label);
    put_size(scr, 1, kToolInk, "SIZE", static_cast<uint64_t>(v.clusters) * v.cluster_bytes);
    put_size(scr, 2, kToolInk, "CLUSTER", v.cluster_bytes);
    if (v.fat_bits == 12) {
        scr.put(4, "FAT12 IS NOT CHECKED", kToolYellow);
        return;
    }
    if (k.phase == CheckPhase::Scan) {
        scr.put(4, "COUNTING FREE SPACE...");
        scr.progress(5, k.c.sector, storage::fat_check_total(v));
        scr.hint("READING THE FAT, NOTHING IS\nWRITTEN. ESC STOPS.");
        return;
    }
    const storage::FatCheck& c = k.c;
    uint32_t y                 = 4;
    put_size(scr, y++, kToolInk, "FREE", static_cast<uint64_t>(c.free) * v.cluster_bytes);
    if (c.first_free != storage::kFatNoValue) scr.putf(y++, kToolInk, "FIRST FREE  %u", static_cast<unsigned>(c.first_free));
    const bool wrong      = storage::fat_fsinfo_wrong(v, c);
    const bool free_wrong = v.fsinfo_free != c.free;
    if (v.fsinfo_lba == 0) {
        scr.row(y++, kToolInk, "FSINFO", "NONE");
    } else if (!wrong) {
        scr.put(y++, k.fixed ? "FSINFO      FIXED" : "FSINFO      RIGHT", kToolGreen);
    } else if (!free_wrong) {
        put_size(scr, y++, kToolInk, "FSINFO", static_cast<uint64_t>(v.fsinfo_free) * v.cluster_bytes);
    } else if (v.fsinfo_free > v.clusters) {
        scr.row(y++, kToolYellow, "FSINFO", "UNKNOWN, WRONG");
    } else {
        put_size(scr, y++, kToolYellow, "FSINFO", static_cast<uint64_t>(v.fsinfo_free) * v.cluster_bytes, ", WRONG");
    }
    if (v.fsinfo_lba != 0) {
        const bool next_wrong = storage::fat_fsinfo_next_wrong(v, c);
        if (v.fsinfo_next == storage::kFatNoValue) {
            scr.put(y++, next_wrong ? "NEXT FREE   NONE, WRONG" : "NEXT FREE   NONE", next_wrong ? kToolYellow : kToolInk);
        } else {
            scr.putf(y++, next_wrong ? kToolYellow : kToolInk, next_wrong ? "NEXT FREE   %u, WRONG" : "NEXT FREE   %u", static_cast<unsigned>(v.fsinfo_next));
        }
    }
    if (v.fat_count < 2) {
        scr.row(y++, kToolInk, "FAT COPIES", "ONE");
    } else if (c.copies_differ == 0) {
        scr.row(y++, kToolGreen, "FAT COPIES", "SAME");
    } else {
        scr.row(y++, kToolYellow, "FAT COPIES", "DIFFER IN %u", static_cast<unsigned>(c.copies_differ));
    }
    scr.putf(y++, c.bad != 0 ? kToolYellow : kToolInk, "BAD         %u CLUSTERS", static_cast<unsigned>(c.bad));
    scr.putf(y++, c.invalid != 0 ? kToolYellow : kToolInk, "BAD LINKS   %u", static_cast<unsigned>(c.invalid));
    scr.put(y++, c.dirty ? "STATE       NOT CLOSED" : "STATE       CLOSED", c.dirty ? kToolYellow : kToolInk);
    scr.row(y++, kToolInk, "TIME", "%u.%u S", static_cast<unsigned>(k.took_ms / 1000u), static_cast<unsigned>(k.took_ms / 100u % 10u));
    if (c.io_error) scr.putf(y++, kToolAlert, "READ ERROR, FAT SECTOR %u", static_cast<unsigned>(c.sector));
    if (k.fix_failed) {
        scr.hint("WRITING FSINFO FAILED.", kToolAlert);
    } else if (wrong && !c.io_error) {
        scr.hint("ENTER - WRITE THE COUNTED\nFREE SPACE AND FIRST FREE\nCLUSTER TO FSINFO.");
    } else {
        scr.hint("ONLY FSINFO IS FIXED HERE;\nIT IS RIGHT.");
    }
}

void tool_render_hid(ToolScreen& scr, const HidView& v) {
    scr.clear();
    if (v.count == 0) scr.put(0, "NO USB HID DEVICES", kToolYellow);
    for (uint32_t i = 0; i < v.count; ++i) {
        const HidRow& r  = v.rows[i];
        const uint32_t y = 2u * i;
        const char* role = r.role == platform::kUsbRoleMouse      ? "MOUSE"
                           : r.role == platform::kUsbRoleKeyboard ? "KEYB"
                           : r.role == platform::kUsbRoleGamepad  ? "PAD"
                                                                  : "NONE";
        scr.putf(y, r.role != 0 ? kToolCyan : kToolYellow, "%u.%u %04X:%04X %s %s", r.addr, r.idx, r.vid, r.pid, role, r.boot ? "BOOT" : "REPORT");
        if (r.role == 0) {
            scr.putf(y + 1u, kToolInk, "  USAGE %04X:%04X", r.top_page, r.top_usage);
        } else if (r.last_len == 0) {
            scr.put(y + 1u, "  NO REPORT YET");
        } else if (!r.decoded) {
            scr.putf(y + 1u, kToolYellow, "  %u B, NOT DECODED", r.last_len);
        } else if (r.role == platform::kUsbRoleKeyboard) {
            scr.putf(y + 1u, kToolInk, "  %u B MOD %02X KEY %02X", r.last_len, r.keys[0], r.keys[1]);
        } else {
            scr.putf(y + 1u, kToolInk, "  %uB X%d Y%d B%04X", r.last_len, static_cast<int>(r.x), static_cast<int>(r.y), r.buttons);
        }
    }
    if (v.save == HidSave::Saved) {
        scr.hint("SAVED: USB_HID.TXT ON CARD.", kToolGreen);
    } else if (v.save == HidSave::Failed) {
        scr.hint("SAVING TO THE CARD FAILED.", kToolAlert);
    } else {
        scr.hint("ENTER - SAVE USB_HID.TXT\nTO THE CARD. HOLD A BUTTON\nOR LEAVE THE DEVICE IDLE.");
    }
}

void tool_render_psram(ToolScreen& scr, const PsramView& v) {
    scr.clear();
    const auto mhz = [&](uint8_t div) { return static_cast<unsigned>(v.sys_hz / 1000000u / (div != 0 ? div : 1u)); };
    char size[16];
    tool_size_text(size, sizeof(size), v.chip_bytes);
    scr.putf(0, kToolInk, "PSRAM %s  NOW %u MHZ RX %u", size, mhz(v.now_div), static_cast<unsigned>(v.now_rx));
    scr.row(2, kToolCyan, "READ DELAY", "1 2 3 4 5 6 7");
    for (uint32_t c = 0; c < kPsramClockCount; ++c) {
        char row[2 * kPsramRxCells + 1];
        for (uint32_t r = 0; r < kPsramRxCells; ++r) {
            const PsramCell cell = v.grid[c][r];
            row[2 * r]           = cell == PsramCell::Pass ? '+' : cell == PsramCell::Fail ? 'X' : cell == PsramCell::Run ? '?' : '.';
            row[2 * r + 1]       = ' ';
        }
        row[2 * kPsramRxCells - 1] = 0;
        scr.putf(3 + c, kToolInk, "%-4sMHZ     %s", kPsramClockNames[c].name, row);
    }
    if (v.has_best) {
        scr.putf(6, kToolGreen, "BEST %s MHZ, READ DELAY %u", kPsramClockNames[v.best_clock].name, static_cast<unsigned>(v.best_rx));
    } else if (!v.nonstop && (v.phase == PsramPhase::Full || v.phase == PsramPhase::Done)) {
        scr.put(6, "NO WORKING CLOCK AND DELAY", kToolAlert);
    }
    if (v.phase == PsramPhase::Full || v.phase == PsramPhase::Done || (v.phase == PsramPhase::Stopped && v.passes + v.permille != 0)) {
        scr.putf(7, kToolInk, "WHOLE CHIP %u MHZ, DELAY %u", mhz(v.full_div), static_cast<unsigned>(v.full_rx));
        if (v.phase == PsramPhase::Full) {
            scr.put(8, util::kMemStepNames[static_cast<uint32_t>(v.step)], kToolYellow);
            scr.progress(9, v.permille, 1000);
        }
        scr.putf(10, v.errors != 0 ? kToolAlert : kToolGreen, "PASSES %u  ERRORS %u", static_cast<unsigned>(v.passes), static_cast<unsigned>(v.errors));
    }
    if (v.errors != 0) {
        scr.putf(11, kToolYellow, "AT %06X %s", static_cast<unsigned>(v.first.word * 4u), util::kMemStepNames[static_cast<uint32_t>(v.first.step)]);
        scr.putf(12, kToolYellow, "WROTE %08X READ %08X", static_cast<unsigned>(v.first.wrote), static_cast<unsigned>(v.first.read));
        const uint8_t dq = util::mem_test_dq(v.bad_bits);
        scr.putf(13, kToolYellow, "BAD BITS %08X DQ %c%c%c%c", static_cast<unsigned>(v.bad_bits), (dq & 1u) ? '0' : '-', (dq & 2u) ? '1' : '-',
                 (dq & 4u) ? '2' : '-', (dq & 8u) ? '3' : '-');
    }
    if (v.phase == PsramPhase::Search || v.phase == PsramPhase::Full) {
        if (v.phase == PsramPhase::Search) scr.put(8, "SEARCHING...", kToolYellow);
        scr.hint("ESC STOPS.");
        return;
    }
    if (v.phase == PsramPhase::Stopped) scr.put(8, "STOPPED", kToolYellow);
    scr.hint("ENTER - FIND CLOCK AND DELAY\nSPACE - TEST NOW, NONSTOP");
    if (v.has_best && v.phase == PsramPhase::Done) scr.put(kHint + 2u, "SET IT IN BOARD BY HAND");
}

void tool_render_audio(ToolScreen& scr, const AudioView& v) {
    using namespace player::audio;
    scr.clear();
    const ToneParams& p = v.p;
    const bool has_freq = p.signal != ToneSignal::Sweep && p.signal != ToneSignal::Silence;
    const auto attr     = [&](uint8_t row) { return v.row == row ? kToolBar : kToolInk; };
    scr.putf(0, attr(0), "SIGNAL      %s", kToneSignalNames[static_cast<uint32_t>(p.signal)]);
    if (has_freq) {
        scr.putf(1, attr(1), "FREQUENCY   %u HZ", static_cast<unsigned>(kToneFreqHz[p.freq]));
    } else {
        scr.put(1, "FREQUENCY   -", attr(1));
    }
    scr.putf(2, attr(2), "LEVEL       %d DBFS", static_cast<int>(kToneLevelDb[p.level]));
    scr.putf(3, attr(3), "CHANNELS    %s", kToneChannelNames[static_cast<uint32_t>(p.channels)]);
    scr.put(5, v.on ? "PLAYING" : "STOPPED", v.on ? kToolGreen : kToolYellow);
    scr.putf(6, kToolInk, "PEAK %d OF 32767", static_cast<int>(p.signal == ToneSignal::Silence ? 0 : test_tone_peak(p.level)));
    static constexpr const char* kWhat[kToneSignals] = {
        "FLAT TOPS MEAN CLIPPING", "RINGING AND SLOPED TOPS", "BENT SIDES: NONLINEARITY", "ENVELOPE IS THE RESPONSE",
        "8 PERIODS ON, 8 OFF",     "ONE SAMPLE PER PERIOD",   "DC OFFSET AND NOISE",
    };
    scr.put(8, kWhat[static_cast<uint32_t>(p.signal)], kToolCyan);
    if (p.signal == ToneSignal::Sweep) scr.put(9, "20 HZ TO 20 KHZ IN 10 S", kToolCyan);
    scr.hint("UP, DOWN - CHOOSE A LINE\nLEFT, RIGHT - CHANGE IT\nENTER - PLAY OR STOP");
}

void tool_render_speed(ToolScreen& scr, const SpeedView& v) {
    scr.clear();
    if (!v.present) {
        scr.put(0, "NO CARD", kToolAlert);
        return;
    }
    scr.put(0, "MHZ    RESULT          KB/S", kToolCyan);
    uint32_t best = kSdSpeedCount;
    for (uint32_t i = 0; i < kSdSpeedCount; ++i) {
        const SpeedRow& r = v.rows[i];
        const char* mhz   = kSdSpeedNames[i].name;
        const uint32_t y  = 1u + i;
        switch (r.state) {
            case SpeedState::Wait:
                scr.putf(y, kToolInk, "%-7s-", mhz);
                break;
            case SpeedState::Run:
                scr.putf(y, kToolInk, "%-7sTESTING...", mhz);
                break;
            case SpeedState::NoHighSpeed:
                scr.putf(y, kToolYellow, "%-7sNO HIGH SPEED", mhz);
                break;
            case SpeedState::Done:
                if (r.differs) {
                    scr.putf(y, kToolAlert, "%-7sDATA DIFFERS    %u", mhz, static_cast<unsigned>(r.kbps));
                } else if (r.errors != 0) {
                    scr.putf(y, kToolYellow, "%-7s%u ERRORS", mhz, static_cast<unsigned>(r.errors));
                } else {
                    scr.putf(y, kToolGreen, "%-7s%-16s%u", mhz, "NO ERRORS", static_cast<unsigned>(r.kbps));
                    best = i;
                }
                break;
        }
    }
    scr.row(7, kToolInk, "IN SETUP", "%s MHZ", kSdSpeedNames[v.setting].name);
    if (v.running) {
        scr.progress(9, v.done, v.total);
        scr.hint("ONLY READS, NOTHING IS\nWRITTEN. ESC STOPS.");
        return;
    }
    if (v.stopped) {
        scr.put(9, "STOPPED", kToolYellow);
    } else if (best < kSdSpeedCount) {
        scr.putf(9, kToolGreen, "FASTEST CLEAN %s MHZ", kSdSpeedNames[best].name);
    } else {
        scr.put(9, "NO CLOCK WITHOUT ERRORS", kToolAlert);
    }
    scr.hint("SET THE CLOCK IN DISKS AND\nDRIVES - SD CARD MHZ.");
}

} // namespace setup::tools