// SPDX-License-Identifier: MIT
// Журнал сеанса: отчёты об отказах, итоги загрузки и плана.
//
// Строки журнала - в функциях SOUNDSINTH_NOINLINE: кадры run_session и
// session_orchestrator_run лежат под run_session_load, самым глубоким путём
// стека Core1 (4 КБ), и буферам печати в них не место.

#include <cinttypes>
#include <cstdio>

#include "platform/compiler.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "core/midi/midi.h"
#include "core/sequencer/song_duration.h"
#include "core/tracker/load_stats.h"

#include "player/state/track.h"

#include "machine/session/session_internal.h"

namespace machine {

namespace {

using soundsinth::kSampleRateHz;

// Счёт отказов с запуска отличает разовый отказ от повторяющихся.
uint32_t s_load_failures = 0;

} // namespace

SOUNDSINTH_NOINLINE void report_load_failure(SessionOrchestrator& orch) {
    ++s_load_failures;
    // Построчно, без общего буфера на стеке Core1: строки отчёта могут
    // перемежаться строками Core0.
    debug_logf("LAST FAILURE #%" PRIu32 " at %" PRIu32 " ms: len=%" PRIu32 " error=%s\n", s_load_failures, platform::mono_ms(), orch.pending_file_length,
               orch.track.load_result.error ? orch.track.load_result.error : "(null)");
    // Причина каждого загрузчика, а не только последнего: иначе на .it
    // с сигнатурой IMPM в логе "unknown or unsupported MOD signature". У
    // журнала VGM загрузчики песен не пробуются, и строк нет.
    for (uint8_t i = 0; i < player::load::kLoaderCount; ++i) {
        const char* why = orch.track.load_result.attempt_errors[i];
        if (why != nullptr) debug_logf("  %-3s: %s\n", player::load::session_loader_name(i), why);
    }
    // Счётчики протокола за эту сессию: видно, не исчерпаны ли попытки.
    // Двумя строками: в буфер debug_logf (192 Б) одна не влезает.
    const protocol::HostProtocol::Counters c = orch.protocol.session_counters();
    debug_logf("  protocol (session): not understood %" PRIu32 ", gave up %" PRIu32 ", unknown %" PRIu32 ", lost byte %" PRIu32 "\n", c.naks, c.nak_giveups,
               c.unknown, c.data_short);
    debug_logf("  protocol (session): short done %" PRIu32 ", arg/data/done overflows %" PRIu32 "/%" PRIu32 "/%" PRIu32 "\n", c.short_done, c.arg_overflow,
               c.data_overflow, c.done_overflow);
}

// Провал - не ошибка трека (кончилась PSRAM, каталог, файл обрезан), но в
// логе должен быть: иначе незагруженный сэмпл виден только по молчащей
// ноте. Числа, а не слова: "PSRAM exhausted" при тысячах свободных страниц
// - другая причина, чем при нуле.
SOUNDSINTH_NOINLINE void log_load_failure(const SessionOrchestrator& orch, uint16_t idx, const char* reason) {
    const uint32_t slots_used = soundsinth::memory::sample_cache_used_count(player::state::g_track_memory.sample_cache);
    char m[320];
    // Прервано - не отказ, а смена трека посреди догрузки: источник закрыт,
    // чтение короткое.
    std::snprintf(m, sizeof(m),
                  "sample %u NOT loaded (failure #%u%s): %s [pages free %" PRIu32 "/%" PRIu32 ", slots used %" PRIu32 "/%u, window missed %" PRIu32 "]\n", idx,
                  orch.track.plan.plan_failed, orch.current_bus_source->aborted() ? ", ABORTED by track change" : "", reason != nullptr ? reason : "?",
                  soundsinth::memory::psram_free_page_count(player::state::g_track_memory.psram),
                  // Фактическое число страниц, а не константа: граница зон подвижная,
                  // по константе свободных выходит больше, чем всего.
                  soundsinth::memory::psram_sample_page_count(player::state::g_track_memory.psram), slots_used, soundsinth::memory::kSampleCacheCatalogCapacity,
                  orch.current_bus_source->window_missed());
    debug_log(m);
}

// Потери разбора трекерного файла.
SOUNDSINTH_NOINLINE void log_tracker_load_stats() {
    const auto& ls = soundsinth::tracker::g_tracker_load_stats;
    char m[224];
    std::snprintf(m, sizeof(m), "load: undecodable %u, dropped %u, sustain loops %u, autovibrato %u, cells unparsed %" PRIu32 "\n", ls.samples_nonresident,
                  ls.samples_dropped, ls.sustain_loops, ls.autovibrato, ls.effect_cells_dropped);
    debug_log(m);
}

SOUNDSINTH_NOINLINE void log_unplanned_failures(const UnplannedFailures& f, uint16_t total) {
    char m[256];
    std::snprintf(m, sizeof(m), "samples NOT loaded: %" PRIu32 " of %u, first %u: %s\n", f.count, total, f.first,
                  f.first_reason != nullptr ? f.first_reason : "?");
    debug_log(m);
}

// Первое вытеснение и каждое kEvictLogStep-е: без строки в логе не отличить
// "работает" от "ни разу не сработало".
SOUNDSINTH_NOINLINE void log_evictions(const SessionOrchestrator& orch, uint16_t pos) {
    char m[160];
    const soundsinth::memory::PsramStore& psram = player::state::g_track_memory.psram;
    std::snprintf(m, sizeof(m), "evict: total %u at order pos %u, reloaded %u, past the map cap %u, pages free %" PRIu32 "%s\n", orch.track.plan.evicted, pos,
                  orch.track.plan.reloaded, orch.track.plan.evict_capped, soundsinth::memory::psram_free_page_count(psram),
                  soundsinth::memory::psram_free_list_broken(psram) ? ", FREE LIST CORRUPTED" : "");
    debug_log(m);
}

// Сбои связи за сессию (приросты с kHcStart). Печатается и при нуле:
// "сбоев не было" отличается от "диагностика выключена". Раз на сессию: на
// конце плана, в отказе или, если сессию сменили раньше, на старте
// следующей.
SOUNDSINTH_NOINLINE void log_session_link(const protocol::HostProtocol::Counters& c, const char* when) {
    char sm[224];
    std::snprintf(sm, sizeof(sm),
                  "window check (%s): frame failures %" PRIu32 ", gave up %" PRIu32 ", unknown %" PRIu32 ", lost byte %" PRIu32 ", short done %" PRIu32
                  ", overflow data/done/arg %" PRIu32 "/%" PRIu32 "/%" PRIu32 ", events lost %" PRIu32 "\n",
                  when, c.naks, c.nak_giveups, c.unknown, c.data_short, c.short_done, c.data_overflow, c.done_overflow, c.arg_overflow, c.events_lost);
    debug_log(sm);
}

// План кончился. Сброса кэша XIP нет: кэш у ядер общий, мимо кэша PSRAM не
// читает никто, а xip_cache_clean_all() из-за обхода errata E11 инвалидирует
// весь кэш с кодом Core0 - под звук щелчки.
SOUNDSINTH_NOINLINE void finish_plan(SessionOrchestrator& orch) {
    log_session_link(orch.protocol.session_counters(), "planned set loaded");
    orch.link_reported = true;
    char m[256];
    const soundsinth::memory::PsramStore& psram = player::state::g_track_memory.psram;
    std::snprintf(m, sizeof(m),
                  "background prefetch done: %u samples, %u failures, evicted %u, pages free %" PRIu32 "/%" PRIu32 "%s, longest step %" PRIu32
                  " ms (sample %u), t=%" PRIu32 " ms\n",
                  orch.track.plan.plan_count, orch.track.plan.plan_failed, orch.track.plan.evicted, soundsinth::memory::psram_free_page_count(psram),
                  soundsinth::memory::psram_sample_page_count(psram), soundsinth::memory::psram_free_list_broken(psram) ? ", FREE LIST CORRUPTED" : "",
                  orch.track.longest_step_us / 1000u, orch.track.longest_step_sample, platform::mono_ms());
    debug_log(m);
}

// Во флеше, а не в цикле Core1: в SRAM выбор строки стоил бы 12 байт.
SOUNDSINTH_NOINLINE void log_host_presence(bool here) {
    debug_log(here ? "prefetch: host is back, running\n" : "prefetch: waiting for the host (host outside the player)\n");
}

SOUNDSINTH_NOINLINE void log_duration(const SessionOrchestrator& orch, uint32_t phase_a_ms) {
    const auto& d = orch.track.load_result.duration;
    debug_logf("duration: %" PRIu32 " ms, rows %" PRIu32 ", ticks %" PRIu32 ", stop=%s (%u,%u)%s, phase A %" PRIu32 " ms\n",
               static_cast<uint32_t>(static_cast<uint64_t>(orch.track.load_result.total_frames) * 1000u / kSampleRateHz), d.rows, d.ticks,
               soundsinth::engine::duration_stop_name(d.stop), d.stop_order_pos, d.stop_row, d.position_goes_back ? ", backwards" : "", phase_a_ms);
}

#if SOUNDSINTH_WITH_MIDI
// Числа загрузки .mid: загрузчик сам не печатает (printf с Core1 посреди
// обмена по шине).
SOUNDSINTH_NOINLINE void log_midi_stats() {
    const auto& st = soundsinth::midi::last_load_stats();
    char mm[192];
    std::snprintf(mm, sizeof(mm), "midi: instr %" PRIu32 ", samples %" PRIu32 ", keymap %" PRIu32 ", env %" PRIu32 " -> arena ~%" PRIu32 " B\n", st.instruments,
                  st.samples, st.keymap_ranges, st.envelopes, st.arena_bytes);
    debug_log(mm);
    if (st.psram_known) {
        std::snprintf(mm, sizeof(mm), "midi: PSRAM pages free %" PRIu32 ", samples need %" PRIu32 " KB, patterns %" PRIu32 " KB\n", st.free_pages,
                      st.samples_need_kb, st.patterns_kb);
        debug_log(mm);
    }
    if (st.steals || st.off_delay_lost || st.vib_lost || st.tempo_deferred || st.tempo_dropped) {
        std::snprintf(mm, sizeof(mm),
                      "midi: losses - steals %" PRIu32 ", note-off without delay %" PRIu32 ", vibrato %" PRIu32 ", tempo deferred %" PRIu32
                      ", past the tempo map %" PRIu32 "\n",
                      st.steals, st.off_delay_lost, st.vib_lost, st.tempo_deferred, st.tempo_dropped);
        debug_log(mm);
    }
    if (st.notes_over_cap || st.notes_no_zone) {
        std::snprintf(mm, sizeof(mm), "midi: silent notes - over 511 instruments %" PRIu32 ", no zone in the bank %" PRIu32 "\n", st.notes_over_cap,
                      st.notes_no_zone);
        debug_log(mm);
    }
}
#else
void log_midi_stats() {}
#endif

SOUNDSINTH_NOINLINE void log_prefetch(const SessionOrchestrator& orch, const PrefetchReport& r) {
    // map - байт карты позиций; 0 - карты нет, вытеснение по last_use.
    const player::load::UseMap& m = orch.track.plan.use_map;
    debug_logf("prefetch: %u of %u samples, %u order pos, %" PRIu32 " ms, failed %u, teardown waited %" PRIu32 " ms, plan %" PRIu32 " ms, map %" PRIu32
               " B, t=%" PRIu32 " ms\n",
               r.samples, orch.track.plan.plan_count, r.positions, r.prefetch_ms, r.failed, r.teardown_ms, r.plan_ms,
               m.words != nullptr ? player::load::use_map_bytes(m) : 0u, platform::mono_ms());
}

} // namespace machine
