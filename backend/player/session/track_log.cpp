// SPDX-License-Identifier: MIT
// Журнал сеанса трека: отчёты об отказах, итоги загрузки и плана.
//
// Строки журнала - в функциях SOUNDSINTH_NOINLINE: кадры загрузки лежат под
// run_session_load, самым глубоким путём стека Core1 (4 КБ), и буферам
// печати в них не место.

#include <cinttypes>
#include <cstdio>

#include "platform/compiler.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "core/codec/loop_unroll.h"
#include "core/midi/midi.h"
#include "core/sample_rate.h"
#include "core/sequencer/song_duration.h"
#include "core/tracker/load_stats.h"

#include "player/session/track_session.h"
#include "player/state/track.h"

namespace player::session {

namespace {

using soundsinth::kSampleRateHz;

// Счёт отказов с запуска отличает разовый отказ от повторяющихся.
uint32_t s_load_failures = 0;

} // namespace

SOUNDSINTH_NOINLINE void report_load_failure() {
    ++s_load_failures;
    const load::SessionLoadResult& r = g_session.track.load_result;
    // Построчно, без общего буфера на стеке Core1: строки отчёта могут
    // перемежаться строками Core0.
    debug_logf("LAST FAILURE #%" PRIu32 " at %" PRIu32 " ms: len=%" PRIu32 " error=%s\n", s_load_failures, platform::mono_ms(), g_session.req->length,
               r.error ? r.error : "(null)");
    // Причина каждого загрузчика, а не только последнего: иначе на .it
    // с сигнатурой IMPM в логе "unknown or unsupported MOD signature". У
    // журнала VGM загрузчики песен не пробуются, и строк нет.
    for (uint8_t i = 0; i < load::kLoaderCount; ++i) {
        const char* why = r.attempt_errors[i];
        if (why != nullptr) debug_logf("  %-3s: %s\n", load::session_loader_name(i), why);
    }
    const TrackClient& c = g_session.req->client;
    if (c.failure_report != nullptr) c.failure_report(c.user);
}

// Провал - не ошибка трека (кончилась PSRAM, каталог, файл обрезан), но в
// логе должен быть: иначе незагруженный сэмпл виден только по молчащей
// ноте. Числа, а не слова: "PSRAM exhausted" при тысячах свободных страниц
// - другая причина, чем при нуле.
SOUNDSINTH_NOINLINE void log_load_failure(uint16_t idx, const char* reason) {
    const uint32_t slots_used = soundsinth::memory::sample_cache_used_count(state::g_track_memory.sample_cache);
    const TrackClient& c      = g_session.req->client;
    const auto& sd            = state::g_song.samples[idx];
    char m[320];
    // Прервано - не отказ, а смена трека посреди догрузки: источник закрыт,
    // чтение короткое.
    std::snprintf(m, sizeof(m),
                  "sample %u NOT loaded (failure #%u%s): %s [pages needed %" PRIu32 ", free %" PRIu32 "/%" PRIu32 ", slots used %" PRIu32
                  "/%u, window missed %" PRIu32 "]\n",
                  idx, g_session.track.plan.plan_failed, source_aborted() ? ", ABORTED by track change" : "", reason != nullptr ? reason : "?",
                  soundsinth::codec::resident_pages(sd.resident_encoding, sd.length_samples),
                  soundsinth::memory::psram_free_page_count(state::g_track_memory.psram),
                  // Фактическое число страниц, а не константа: граница зон подвижная,
                  // по константе свободных выходит больше, чем всего.
                  soundsinth::memory::psram_sample_page_count(state::g_track_memory.psram), slots_used, soundsinth::memory::kSampleCacheCatalogCapacity,
                  c.source_misses != nullptr ? c.source_misses(c.user) : 0u);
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
SOUNDSINTH_NOINLINE void log_evictions(uint16_t pos) {
    char m[160];
    const soundsinth::memory::PsramStore& psram = state::g_track_memory.psram;
    const load::ProgressiveLoader& p            = g_session.track.plan;
    std::snprintf(m, sizeof(m), "evict: total %u at order pos %u, reloaded %u, past the map cap %u, pages free %" PRIu32 "%s\n", p.evicted, pos, p.reloaded,
                  p.evict_capped, soundsinth::memory::psram_free_page_count(psram),
                  soundsinth::memory::psram_free_list_broken(psram) ? ", FREE LIST CORRUPTED" : "");
    debug_log(m);
}

// План кончился. Сброса кэша XIP нет: кэш у ядер общий, мимо кэша PSRAM не
// читает никто, а xip_cache_clean_all() из-за обхода errata E11 инвалидирует
// весь кэш с кодом Core0 - под звук щелчки.
SOUNDSINTH_NOINLINE void finish_plan() {
    const TrackClient& c = g_session.req->client;
    if (c.plan_done != nullptr) c.plan_done(c.user);
    const Track& t = g_session.track;
    char m[256];
    const soundsinth::memory::PsramStore& psram = state::g_track_memory.psram;
    std::snprintf(m, sizeof(m),
                  "background prefetch done: %u samples, %u failures, evicted %u, pages free %" PRIu32 "/%" PRIu32 "%s, longest step %" PRIu32
                  " ms (sample %u), t=%" PRIu32 " ms\n",
                  t.plan.plan_count, t.plan.plan_failed, t.plan.evicted, soundsinth::memory::psram_free_page_count(psram),
                  soundsinth::memory::psram_sample_page_count(psram), soundsinth::memory::psram_free_list_broken(psram) ? ", FREE LIST CORRUPTED" : "",
                  t.longest_step_us / 1000u, t.longest_step_sample, platform::mono_ms());
    debug_log(m);
}

SOUNDSINTH_NOINLINE void log_duration(uint32_t phase_a_ms) {
    const load::SessionLoadResult& r = g_session.track.load_result;
    const auto& d                    = r.duration;
    debug_logf("duration: %" PRIu32 " ms, rows %" PRIu32 ", ticks %" PRIu32 ", stop=%s (%u,%u)%s, phase A %" PRIu32 " ms\n",
               static_cast<uint32_t>(static_cast<uint64_t>(r.total_frames) * 1000u / kSampleRateHz), d.rows, d.ticks,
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

SOUNDSINTH_NOINLINE void log_prefetch(const PrefetchReport& r) {
    // map - байт карты позиций; 0 - карты нет, вытеснение по last_use.
    const load::UseMap& m = g_session.track.plan.use_map;
    debug_logf("prefetch: %u of %u samples, %u order pos, %" PRIu32 " ms, failed %u, teardown waited %" PRIu32 " ms, plan %" PRIu32 " ms, map %" PRIu32
               " B, meta in arena %" PRIu32 " B, t=%" PRIu32 " ms\n",
               r.samples, g_session.track.plan.plan_count, r.positions, r.prefetch_ms, r.failed, r.teardown_ms, r.plan_ms,
               m.words != nullptr ? load::use_map_bytes(m) : 0u, g_session.track.load_result.meta_in_arena, platform::mono_ms());
}

SOUNDSINTH_NOINLINE void log_streams() {
    const load::SampleStreams& st = g_session.track.streams;
    if (st.opened == 0 && st.late_whole == 0) return;
    debug_logf("streams: opened %u, late chunks %u, late samples %u, worst %" PRIu32 " ms\n", st.opened, st.late, st.late_whole,
               static_cast<uint32_t>(static_cast<uint64_t>(st.worst_late) * 1000u / kSampleRateHz));
}

SOUNDSINTH_NOINLINE void log_start(uint16_t by_positions, uint32_t loaded_bytes, uint32_t forecast) {
    debug_logf("start: %u samples by the first positions, %" PRIu32 " KB loaded before the sound, forecast %" PRIu32 " KB/s\n", by_positions,
               loaded_bytes / 1024u, forecast / 1000u);
}

} // namespace player::session
