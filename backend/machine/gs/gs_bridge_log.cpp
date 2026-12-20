// SPDX-License-Identifier: MIT
// Эмуляция General Sound: сводка счётчиков в журнал.

#include "machine/gs/gs_bridge.h"

#include <cinttypes>
#include <cstdio>

#include "platform/log.h"

#include "player/state/playback.h"
#include "player/state/telemetry.h"

#include "machine/gs/fx_player.h"
#include "machine/gs/gs_bridge_state.h"

namespace machine::gs {

using namespace bridge;

namespace {

// Счётчики портов, потока и модулей - первая строка журнала GS. line -
// буфер строки вызывающего, не меньше 208 байт.
void log_gs_ports(char* line, size_t size) {
    std::snprintf(line, size,
                  "gs: cmd=%" PRIu32 " dat=%" PRIu32 " rd=%" PRIu32 " st=- | stream %" PRIu32 " B, modules %" PRIu32 ", failures %" PRIu32
                  ", ring full %" PRIu32 ", queue lost %" PRIu32 " | last=%02X status=%02X unknown=%02X x%" PRIu32 "\n",
                  s_stats.writes_cmd, s_stats.writes_dat, s_stats.reads_dat, s_dev.stream_bytes(), s_stats.module_loads, s_stats.module_fails,
                  static_cast<uint32_t>(s_rx.full), s_busq.lost, static_cast<unsigned>(s_dev.last_command()), static_cast<unsigned>(s_dev.read_status()),
                  static_cast<unsigned>(s_dev.unknown_command()), s_dev.unknown_count());
    debug_log(line);
}

void log_gs_resident_and_transport() {
    // Экран плеера: резидент отдаёт блок состояния по #EE/#EF, а следом
    // ведёт поддиалог "позиция -> килобайт паттерна", который закрывается
    // #FF. Пустые паттерны на экране - это asks больше served.
    debug_logf("gs: resident %s | #EE x%u #EF x%u close #FF x%u | pattern asks %" PRIu32 " served %" PRIu32 ", last pos %02X -> pattern %02X | image %" PRIu32
               " B\n",
               s_dev.resident_active() ? "live" : "gone", static_cast<unsigned>(s_dev.command_count(devices::gs::kResidentState)),
               static_cast<unsigned>(s_dev.command_count(devices::gs::kResidentStateVolume)),
               static_cast<unsigned>(s_dev.command_count(devices::gs::kResidentNoPattern)), s_dev.pattern_asks(), s_dev.pattern_served(),
               static_cast<unsigned>(s_dev.last_pattern_pos()), static_cast<unsigned>(s_dev.last_pattern_num()), s_dev.module_len());

    // Управление проигрыванием. Конца трека для GS нет, поэтому
    // повтор до первой #32 - норма; по счётчикам видно, шлёт ли плеер
    // останов вообще и когда именно.
    debug_logf("gs: transport play #31 x%u stop #32 x%u cont #33 x%u | paused %u\n", static_cast<unsigned>(s_dev.command_count(devices::gs::kCmdPlayModule)),
               static_cast<unsigned>(s_dev.command_count(devices::gs::kCmdStopModule)), static_cast<unsigned>(s_dev.command_count(devices::gs::kCmdContModule)),
               player::state::g_playback_paused.load(std::memory_order_relaxed) ? 1u : 0u);
}

void log_gs_midi_and_fx() {
    // Проигрыватель MIDI. Печатается, только когда залитый код запускали: по
    // длине и сумме видно, какой код прошёл мимо опознания, а по числу
    // порций - идёт ли расписание вообще.
    if (s_dev.last_blob_len() != 0) {
        debug_logf("gs: blob #%04X crc %08" PRIX32 " | midi active %u ready %u, tracks %u, frames %" PRIu32 " (empty %" PRIu32 "), bytes %" PRIu32 "\n",
                   static_cast<unsigned>(s_dev.last_blob_len()), s_dev.last_blob_crc(), s_dev.midi_active() ? 1u : 0u, s_midi.ready() ? 1u : 0u,
                   static_cast<unsigned>(s_midi.track_count()), s_dev.midi_frames_served(), s_dev.midi_frames_empty(), s_midi.bytes_out());
    }

    // Эффекты. Строка печатается, только когда сэмплы были - в обычной
    // работе ей неоткуда взяться, а буфер журнала лишнего не вмещает.
    // refused - #38 без места в таблице, waited - запуск ждал байтов.
    if (s_dev.fx_count() != 0) {
        const devices::gs::FxSample& fx = s_dev.fx_sample(s_dev.current_fx());
        debug_logf("gs: fx %u ok %" PRIu32 " lost %" PRIu32 " refused %" PRIu32 " waited %" PRIu32 ", %" PRIu32
                   " B | cur #%02X note %u vol %02X prio %02X seek %X/%X loop %u\n",
                   static_cast<unsigned>(s_dev.fx_count()), s_fxrx.loaded, s_fxrx.lost, s_dev.fx_refused(), fx_player().waited(), s_fxrx.written,
                   static_cast<unsigned>(s_dev.current_fx()), static_cast<unsigned>(fx.note), static_cast<unsigned>(fx.volume),
                   static_cast<unsigned>(fx.priority), static_cast<unsigned>(fx.seek_first), static_cast<unsigned>(fx.seek_last), fx.loop ? 1u : 0u);
    }
}

void log_gs_telemetry() {
    // Данные блока состояния. Позиция обязана идти вперёд: стоячая
    // позиция значит, что плеер паттерн перезапрашивать не будет вовсе.
    // sent - ноты и уровни, как они уходят в карту; engine - сырые от движка.
    debug_logf("gs: telemetry order %02X row %02X speed %02X | sent notes %02X %02X %02X %02X levels %02X %02X %02X %02X | engine %02X %02X %02X %02X\n",
               static_cast<unsigned>(player::state::g_order_pos.load(std::memory_order_relaxed) & 0xffu),
               static_cast<unsigned>(player::state::g_row_pos.load(std::memory_order_relaxed) & 0xffu),
               static_cast<unsigned>(player::state::g_speed.load(std::memory_order_relaxed)),
               static_cast<unsigned>(s_dev.telemetry_byte(devices::gs::kTelemetryNotes)),
               static_cast<unsigned>(s_dev.telemetry_byte(devices::gs::kTelemetryNotes + 1)),
               static_cast<unsigned>(s_dev.telemetry_byte(devices::gs::kTelemetryNotes + 2)),
               static_cast<unsigned>(s_dev.telemetry_byte(devices::gs::kTelemetryNotes + 3)),
               static_cast<unsigned>(s_dev.telemetry_byte(devices::gs::kTelemetryLevels)),
               static_cast<unsigned>(s_dev.telemetry_byte(devices::gs::kTelemetryLevels + 1)),
               static_cast<unsigned>(s_dev.telemetry_byte(devices::gs::kTelemetryLevels + 2)),
               static_cast<unsigned>(s_dev.telemetry_byte(devices::gs::kTelemetryLevels + 3)),
               static_cast<unsigned>(player::state::g_channel_note[0].load(std::memory_order_relaxed)),
               static_cast<unsigned>(player::state::g_channel_note[1].load(std::memory_order_relaxed)),
               static_cast<unsigned>(player::state::g_channel_note[2].load(std::memory_order_relaxed)),
               static_cast<unsigned>(player::state::g_channel_note[3].load(std::memory_order_relaxed)));

    // Разбивка отказов - своей строкой и только когда они есть: буфер
    // журнала лишнего не вмещает, а в исправной работе печатать нечего.
    if (s_stats.module_fails != 0) {
        debug_logf("gs: failures - hole %" PRIu32 ", cut %" PRIu32 ", short %" PRIu32 "\n", s_stats.fails_lost, s_stats.fails_overflow, s_stats.fails_short);
    }
}

constexpr uint32_t kTopCommands = 4;

// Самые частые команды за один проход: каждый счётчик читается один раз
// (растут при разборе очереди команд, пока здесь идёт обход). По
// убыванию числа, при равенстве меньший код раньше. Возврат - сколько
// ячеек заполнено.
uint32_t top_commands(uint8_t codes[kTopCommands], uint16_t counts[kTopCommands]) {
    uint32_t count = 0;
    for (uint32_t c = 0; c < 256; ++c) {
        const uint16_t n = s_dev.command_count(static_cast<uint8_t>(c));
        if (n == 0) continue;
        if (count == kTopCommands && n <= counts[kTopCommands - 1]) continue;
        if (count < kTopCommands) ++count;
        uint32_t i = count - 1;
        while (i > 0 && n > counts[i - 1]) {
            counts[i] = counts[i - 1];
            codes[i]  = codes[i - 1];
            --i;
        }
        counts[i] = n;
        codes[i]  = static_cast<uint8_t>(c);
    }
    return count;
}

// line - буфер строки вызывающего, не меньше 128 байт.
void log_gs_top_commands(char* line, size_t size) {
    uint8_t codes[kTopCommands]   = {};
    uint16_t counts[kTopCommands] = {};
    const uint32_t count          = top_commands(codes, counts);
    int off                       = std::snprintf(line, size, "gs: most frequent:");
    for (uint32_t i = 0; i < count && off < static_cast<int>(size); ++i) {
        off += std::snprintf(line + off, size - off, " %02X x%u", static_cast<unsigned>(codes[i]), static_cast<unsigned>(counts[i]));
    }
    if (off < static_cast<int>(size)) std::snprintf(line + off, size - off, "\n");
    debug_log(line);
}

} // namespace

void bridge_log_stats() {
    if (!(s_stats.writes_cmd || s_stats.writes_dat || s_stats.reads_dat)) return;
    // Одна строка за раз: debug_log копирует её в кольцо. Порядок строк
    // не менять - по нему читают логи платы.
    char gm[208];
    log_gs_ports(gm, sizeof(gm));
    log_gs_resident_and_transport();
    log_gs_midi_and_fx();
    log_gs_telemetry();
    log_gs_top_commands(gm, sizeof(gm));
}

} // namespace machine::gs
