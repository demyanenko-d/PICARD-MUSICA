// SPDX-License-Identifier: MIT
#include "setup/tools/tool_log.h"

#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "platform/log.h"
#include "platform/log_rings.h"
#include "platform/psram_tune.h"
#include "util/log_history.h"

#include "devices/sd/card_protocol.h"
#include "devices/sd/sd_protocol.h"
#include "devices/storage/fat_check.h"
#include "devices/storage/volumes.h"

#include "player/config/config.h"
#include "player/config/config_service.h"

#include "setup/tools/tool_speed.h"

namespace setup::tools {

using namespace ui;

namespace sd = devices::sd;

namespace {

constexpr uint32_t kMaxFiles = 99;

bool write_out(void* user, const uint8_t* p, uint32_t n) {
    UINT put = 0;
    return f_write(static_cast<FIL*>(user), p, n, &put) == FR_OK && put == n;
}

bool write_text(FIL& f, const char* s) {
    return write_out(&f, reinterpret_cast<const uint8_t*>(s), static_cast<uint32_t>(std::strlen(s)));
}

// Частоты теста: опознания, нижняя и обычная рабочие.
constexpr uint32_t kTestHz[] = {400000u, 12500000u, 25000000u};

// Байты в строку шестнадцатеричными парами.
void hex(char* out, uint32_t cap, const uint8_t* p, uint32_t n) {
    out[0] = 0;
    for (uint32_t i = 0; i < n && 3u * i + 3u < cap; ++i) {
        std::snprintf(out + 3u * i, cap - 3u * i, "%02X ", p[i]);
    }
}

// Сектор строками по 16 байт с текстом; повтор прошлой строки - "*",
// последняя строка всегда.
void dump_sector(uint32_t lba, const uint8_t* s) {
    debug_logf("cardtest:   sector %" PRIu32 ":\n", lba);
    bool skipped = false;
    for (uint32_t off = 0; off < sd::kBlockBytes; off += 16u) {
        if (off != 0 && off + 16u < sd::kBlockBytes && std::memcmp(s + off, s + off - 16u, 16) == 0) {
            if (!skipped) debug_log("cardtest:   *\n");
            skipped = true;
            continue;
        }
        skipped = false;
        char h[3 * 16 + 1];
        char a[16 + 1];
        hex(h, sizeof(h), s + off, 16);
        for (uint32_t i = 0; i < 16u; ++i) {
            a[i] = s[off + i] >= 0x20 && s[off + i] < 0x7f ? static_cast<char>(s[off + i]) : '.';
        }
        a[16] = 0;
        debug_logf("cardtest:   %03" PRIX32 "  %s %s\n", off, h, a);
    }
}

// Строка о блоке пробы: токен, CRC, первые байты.
void log_block(const char* what, const sd::SdProbeBlock& b, const uint8_t* data) {
    char head[3 * 8 + 1];
    if (b.token == sd::kTokenStartBlock) {
        hex(head, sizeof(head), data, 8);
        debug_logf("cardtest:   %s: token FE after %u bytes, crc %s (card %04X, counted %04X), data %s\n", what, b.waited,
                   b.crc_card == b.crc_calc ? "ok" : "BAD", b.crc_card, b.crc_calc, head);
    } else if (b.token == sd::kIdleByte) {
        debug_logf("cardtest:   %s: no token in %u ms (%u bytes of FF)\n", what, 200u, b.waited);
    } else {
        debug_logf("cardtest:   %s: error token %02X after %u bytes\n", what, b.token, b.waited);
    }
}

// Проба чтения: строка о команде и о каждом блоке. true - все блоки
// пришли с верной CRC.
bool probe(const char* what, uint8_t cmd, uint32_t lba, uint32_t count, uint8_t* buf) {
    sd::SdProbe p;
    if (!sd::sd_card_probe(cmd, lba, count, buf, p)) {
        debug_logf("cardtest: %s: card busy or absent\n", what);
        return false;
    }
    if (p.r1 != 0) {
        debug_logf("cardtest: %s: R1 %02X - command refused\n", what, p.r1);
        return false;
    }
    debug_logf("cardtest: %s: R1 00\n", what);
    bool ok = p.count == (cmd == sd::kCmd18 ? count : 1u);
    for (uint32_t i = 0; i < p.count; ++i) {
        char b[16];
        std::snprintf(b, sizeof(b), "block %u", static_cast<unsigned>(i));
        log_block(b, p.block[i], buf + i * sd::kBlockBytes);
        ok = ok && p.block[i].token == sd::kTokenStartBlock && p.block[i].crc_card == p.block[i].crc_calc;
    }
    return ok;
}

} // namespace

LogSaved log_save(uint8_t drive, FATFS& fs, FIL& f) {
    LogSaved s{};
    s.done = true;
    if (!devices::storage::volume_attach(drive, &fs)) {
        s.why = drive == devices::storage::kVolumeUsb ? "NO FAT USB DISK" : "NO FAT CARD";
        debug_logf("log: save failed: %s\n", s.why);
        return s;
    }
    // Первый свободный номер; сбой носителя - не "занято", а отказ.
    FRESULT fr = FR_OK;
    uint32_t n = 1;
    for (; n <= kMaxFiles; ++n) {
        std::snprintf(s.name, sizeof(s.name), "%s/PICARD%02u.TXT", devices::storage::volume_prefix(drive), static_cast<unsigned>(n));
        FILINFO fi;
        fr = f_stat(s.name, &fi);
        if (fr != FR_OK) break;
    }
    if (fr == FR_NO_FILE) fr = f_open(&f, s.name, FA_WRITE | FA_CREATE_NEW);
    if (fr != FR_OK || n > kMaxFiles) {
        s.why = n > kMaxFiles ? "99 LOG FILES ALREADY" : "DISK ERROR";
        debug_logf("log: save to %s failed: %s (fr %d)\n", s.name, s.why, static_cast<int>(fr));
        return s;
    }
    // Пауза до сведений: шапка файла и выгрузка - об одном и том же.
    util::log_history_pause(true);
    const util::LogHistoryInfo h = util::log_history_info();
    char line[160];
    std::snprintf(line, sizeof(line),
                  "PI-CARD MUSICA %s, board log: %" PRIu32 " bytes of text, %" PRIu32 " packed in %" PRIu32 " blocks, %" PRIu32 " bytes lost\r\n\r\n",
                  SOUNDSINTH_VERSION_STR, h.text, h.packed, h.blocks, h.lost);
    bool ok = write_text(f, line);
    if (!h.attached) ok = ok && write_text(f, "no log history: PSRAM did not pass the boot test\r\n");
    // Буфер распаковки - начало PSRAM: в конфигураторе её никто не занимает.
    ok = ok && util::log_history_dump(&write_out, &f, platform::psram_test_window().direct);
    util::log_history_pause(false);
    ok    = f_close(&f) == FR_OK && ok;
    s.ok  = ok;
    s.why = ok ? nullptr : "WRITE FAILED";
    debug_logf("log: saved to %s: %s\n", s.name, ok ? "ok" : "FAILED");
    return s;
}

void tool_render_log_save(ToolScreen& scr, const LogSaved& s, uint8_t drive) {
    const util::LogHistoryInfo h = util::log_history_info();
    scr.clear();
    if (!h.attached) {
        scr.put(0, "NO LOG HISTORY: PSRAM FAILED", kToolYellow);
    } else {
        scr.putf(0, kToolInk, "%-12s%" PRIu32 " KB", "LOG TEXT", h.text / 1024u);
        scr.putf(1, kToolInk, "%-12s%" PRIu32 " KB", "PACKED", h.packed / 1024u);
        scr.putf(2, kToolInk, "%-12s%" PRIu32 " BYTES", "LOST", h.lost);
    }
    if (s.done) {
        scr.row(4, s.ok ? kToolGreen : kToolYellow, s.ok ? "SAVED" : "NOT SAVED", "%s", s.ok ? s.name + 3 : s.why);
    }
    scr.put(kToolHintLine, drive == devices::storage::kVolumeUsb ? "ENTER: SAVE TO THE USB DISK." : "ENTER: SAVE TO THE CARD.", kToolCyan);
    scr.put(kToolHintLine + 1, "SEND THE FILE WITH YOUR", kToolCyan);
    scr.put(kToolHintLine + 2, "DESCRIPTION OF THE PROBLEM.", kToolCyan);
}

void CardTest::start() {
    *this = CardTest{};
    step_ = 0;
}

void CardTest::dump_add(uint32_t lba) {
    for (uint32_t i = 0; i < dumps_; ++i) {
        if (dump_[i] == lba) return;
    }
    if (dumps_ < kDumpMax) dump_[dumps_++] = lba;
}

// Чтение для разбора тома: каждый сектор - строкой и в список дампа.
bool CardTest::layout_read(void* user, uint32_t lba, uint8_t* dst) {
    const bool ok = sd::sd_card_read_sector(lba, dst);
    debug_logf("cardtest:   read sector %" PRIu32 ": %s\n", lba, ok ? "ok" : "FAILED");
    static_cast<CardTest*>(user)->dump_add(lba);
    return ok;
}

void CardTest::layout_step(FATFS& fs, uint8_t* buf) {
    namespace st = devices::storage;
    debug_log("cardtest: ---- volume layout at the set clock\n");
    st::FatVolume v;
    const devices::hal::SectorIo io{&CardTest::layout_read, nullptr, this};
    if (st::fat_volume_open(io, buf, v)) {
        fat_bits_ = v.fat_bits;
        part_lba_ = v.part_lba;
        debug_logf("cardtest:   FAT%u from sector %" PRIu32 ", %u FATs of %" PRIu32 " sectors at %" PRIu32 ", %" PRIu32 " clusters of %" PRIu32
                   " B, label '%s'\n",
                   v.fat_bits, v.part_lba, v.fat_count, v.fat_size, v.fat_lba, v.clusters, v.cluster_bytes, v.label);
        if (v.fsinfo_lba != 0) {
            debug_logf("cardtest:   FSINFO at %" PRIu32 ": free %" PRIu32 ", next %" PRIu32 "\n", v.fsinfo_lba, v.fsinfo_free, v.fsinfo_next);
        } else if (v.fat_bits == 32) {
            debug_log("cardtest:   FSINFO missing or bad signatures\n");
        }
        // Первый сектор FAT и первый за FAT: корень FAT16, кластер 2 FAT32.
        dump_add(v.fat_lba);
        dump_add(v.fat_lba + v.fat_count * v.fat_size);
    } else {
        debug_log("cardtest:   no FAT volume found (exFAT, NTFS or damaged table?)\n");
    }
    // Монтирование FatFs своим FATFS - если том ещё ничей, потом снять.
    if (st::volume_mounted(st::kVolumeCard)) {
        debug_log("cardtest:   FatFs: card volume already mounted\n");
    } else {
        const bool ok = st::volume_attach(st::kVolumeCard, &fs);
        if (ok) st::volume_detach(st::kVolumeCard);
        debug_logf("cardtest:   FatFs mount: %s\n", ok ? "ok" : "FAILED");
    }
}

void CardTest::clock_step(uint32_t k, uint8_t* buf) {
    const uint32_t c       = k / kClockSteps;
    const uint32_t s       = k % kClockSteps;
    const uint32_t sectors = sd::sd_card_info().sector_count;
    if (s == 0) {
        const uint32_t hz = sd::sd_card_set_speed(kTestHz[c]);
        debug_logf("cardtest: ---- SPI clock %" PRIu32 " kHz asked, %" PRIu32 " kHz set\n", kTestHz[c] / 1000u, hz / 1000u);
        return;
    }
    char what[48];
    if (s <= kLbas) {
        const uint32_t lbas[kLbas] = {0, 1, 2048, sectors / 2u, sectors != 0 ? sectors - 1u : 0u};
        std::snprintf(what, sizeof(what), "CMD17 sector %" PRIu32, lbas[s - 1u]);
        if (probe(what, sd::kCmd17, lbas[s - 1u], 1, buf)) ++reads_ok_[c];
        return;
    }
    std::snprintf(what, sizeof(what), "CMD18 sectors 0-1");
    if (probe(what, sd::kCmd18, 0, 2, buf)) ++reads_ok_[c];
}

bool CardTest::step(FATFS& card_fs, uint8_t* buf) {
    if (!running() || platform::log_pending()) return false;
    const uint32_t clocks_at = 2;
    if (step_ == 0) {
        debug_logf("cardtest: ===== card test, firmware %s, card clock setting %" PRIu32 " kHz\n", SOUNDSINTH_VERSION_STR,
                   player::config::kSdSpeedHz[player::config::settings().sd_speed] / 1000u);
        health_  = sd::sd_card_health_mark();
        init_ok_ = sd::sd_card_init();
        sd::sd_card_log_handshake();
    } else if (step_ == 1) {
        if (init_ok_) {
            regs_ok_ = probe("CMD10 CID", sd::kCmd10, 0, 1, buf);
            char h[3 * 16 + 1];
            hex(h, sizeof(h), buf, 16);
            debug_logf("cardtest:   CID %s\n", h);
            regs_ok_ = probe("CMD9 CSD", sd::kCmd9, 0, 1, buf) && regs_ok_;
            hex(h, sizeof(h), buf, 16);
            debug_logf("cardtest:   CSD %s\n", h);
        }
    } else if (step_ < clocks_at + kClocks * kClockSteps) {
        if (init_ok_) clock_step(step_ - clocks_at, buf);
    } else if (step_ == clocks_at + kClocks * kClockSteps) {
        (void)sd::sd_card_set_speed(player::config::kSdSpeedHz[player::config::settings().sd_speed]);
        const bool ok = init_ok_ && sd::sd_card_read_sector(0, buf);
        debug_logf("cardtest: ---- driver read of sector 0 at the set clock: %s\n", ok ? "ok" : "FAILED");
        sd::sd_card_log_health_since(health_);
        debug_logf("cardtest: ===== reads ok: %u, %u, %u of %u at 400 kHz, 12.5 MHz, 25 MHz\n", reads_ok_[0], reads_ok_[1], reads_ok_[2],
                   static_cast<unsigned>(kLbas + 1u));
    } else if (step_ == clocks_at + kClocks * kClockSteps + 1) {
        if (init_ok_) layout_step(card_fs, buf);
    } else if (step_ == clocks_at + kClocks * kClockSteps + 2) {
        // Сектор за шаг: дамп - 32 строки, кольцо строк мало.
        if (dumped_ < dumps_) {
            const uint32_t lba = dump_[dumped_++];
            if (sd::sd_card_read_sector(lba, buf)) {
                dump_sector(lba, buf);
            } else {
                debug_logf("cardtest:   sector %" PRIu32 ": read FAILED\n", lba);
            }
            return true;
        }
    }
    ++step_;
    return true;
}

void CardTest::save(FATFS& usb_fs, FIL& f) {
    saved_ = log_save(devices::storage::kVolumeUsb, usb_fs, f);
}

void CardTest::render(ToolScreen& scr) const {
    bool reads = true;
    for (const uint8_t r : reads_ok_) {
        reads = reads && r == kLbas + 1u;
    }
    if (running()) {
        scr.row(0, kToolInk, "CARD TEST", "STEP %u OF %u", static_cast<unsigned>(step_ + 1u), static_cast<unsigned>(kSteps));
    } else {
        const char* why = stopped_ ? "STOPPED" : !init_ok_ ? "INIT FAILED" : !regs_ok_ ? "BAD CID OR CSD" : !reads ? "READ ERRORS" : "OK";
        scr.row(0, why[0] == 'O' ? kToolGreen : kToolYellow, "CARD TEST", "%s", why);
    }
    // Чтения на 400 кГц, 12.5 и 25 МГц: сколько из kLbas + 1 прошло.
    if (step_ > 2 && init_ok_) {
        scr.row(1, reads ? kToolGreen : kToolYellow, "READS", "%u %u %u OF %u", reads_ok_[0], reads_ok_[1], reads_ok_[2], static_cast<unsigned>(kLbas + 1u));
    }
    if (saved_.done) {
        scr.row(kToolBodyLines - 1u, saved_.ok ? kToolGreen : kToolYellow, saved_.ok ? "SAVED" : "NOT SAVED", "%s", saved_.ok ? saved_.name + 3 : saved_.why);
    }
}

// --- Экраны ---

void LogSaveTool::open(ToolScreen& scr) {
    saved_ = LogSaved{};
    tool_render_log_save(scr, saved_, drive_);
}

void LogSaveTool::key(ToolScreen& scr, uint8_t k) {
    if (k != kToolKeyEnter) return;
    saved_ = log_save(drive_, drive_ == devices::storage::kVolumeUsb ? b_.usb_fs : b_.fs, b_.file);
    tool_render_log_save(scr, saved_, drive_);
    scr.publish();
}

} // namespace setup::tools