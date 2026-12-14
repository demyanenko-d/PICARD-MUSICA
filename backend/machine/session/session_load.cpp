// SPDX-License-Identifier: MIT
// Загрузка трека по фазам: разбор, план, префетч.

#include <cinttypes>
#include <new> // размещающий new источника сессии

#include "platform/compiler.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "core/config.h" // SOUNDSINTH_END_FADE_SECONDS
#include "core/midi/midi.h"

#include "player/base/config.h" // SOUNDSINTH_MIDI_PREFETCH_SECONDS
#include "player/state/playback.h"
#include "player/state/telemetry.h"
#include "player/state/track.h"

#include "machine/core1_diag.h"
#include "machine/gs/gs_bridge.h"
#include "machine/protocol/track_meta.h"
#include "machine/session/session_internal.h"
#include "machine/session/stream_load.h"

namespace machine {

namespace {

using soundsinth::kSampleRateHz;
constexpr uint32_t kEndFadeFrames = SOUNDSINTH_END_FADE_SECONDS * kSampleRateHz;

// Шаги сессии встроены в run_session (SOUNDSINTH_ALWAYS_INLINE): под
// phase_a_parse лежит run_session_load - самый глубокий путь стека Core1,
// лишний кадр между ними нежелателен.

// Фаза A - метаданные без PCM и план. Буфер загрузчика к этому моменту
// свободен. false - файл не распознан или битый.
SOUNDSINTH_ALWAYS_INLINE bool phase_a_parse(SessionOrchestrator& orch) {
    player::load::progressive_attach_plan(orch.track.plan, reinterpret_cast<uint16_t*>(player::state::g_track_memory.loader_scratch_buffer));
    const uint32_t started_us = platform::mono_us();
    const bool ok =
        player::load::run_session_load(orch.current_bus_source->as_byte_source(), player::state::g_track_memory, player::state::g_song, orch.track.load_result,
                                       /*metadata_only=*/true, player::load::plan_arrays_of(orch.track.plan), &orch.track.plan.use_map);
    if (!ok) return false;
    // Затухание перед концом: последние секунды, у короткого трека - не
    // больше четверти. Длина не продлевается: возвратом к пройденной строке
    // кончается почти любая песня, и за концом звучало бы её начало.
    if (const uint32_t total = orch.track.load_result.total_frames; total != 0) {
        orch.track.end_fade = total / 4u < kEndFadeFrames ? total / 4u : kEndFadeFrames;
    }
    protocol::publish_file_info(orch.track.load_result.total_frames, player::state::g_song);
    protocol::publish_track_meta(orch.protocol, orch.track.load_result.format, &player::state::g_song);
    log_duration(orch, (platform::mono_us() - started_us) / 1000u);
    if (orch.track.load_result.format == player::load::TrackFormat::Midi) {
        log_midi_stats();
    } else {
        log_tracker_load_stats();
    }
    return true;
}

// Позиций .mid на SOUNDSINTH_MIDI_PREFETCH_SECONDS - по кадрам начала
// паттернов, посчитанным при разборе (проход секвенсора прогнал бы весь
// трек через конвертер заново); 0 - не .mid. Граница по времени, а не по
// паттернам: их длина зависит от сетки и темпа.
SOUNDSINTH_ALWAYS_INLINE uint16_t midi_positions_by_time([[maybe_unused]] const SessionOrchestrator& orch) {
#if SOUNDSINTH_MIDI_PREFETCH_SECONDS && SOUNDSINTH_WITH_MIDI
    if (orch.track.load_result.format == player::load::TrackFormat::Midi) {
        return soundsinth::midi::order_positions_in_frames(SOUNDSINTH_MIDI_PREFETCH_SECONDS * kSampleRateHz);
    }
#endif
    return 0;
}

// Фаза B - план, фаза C - префетч: сэмплы первых позиций, остальное фоном
// под звук. Брошенную по дороге сессию видит reset_by_host.
SOUNDSINTH_ALWAYS_INLINE void plan_and_prefetch(SessionOrchestrator& orch, uint32_t teardown_wait_ms) {
    const uint16_t by_time = midi_positions_by_time(orch);
    // Это же упреждение фоновой догрузки. Только для .mid: у трекерных
    // подкачка не мерена. Замер на 114499 файлах при 200 КБ/с - девяти из
    // десяти хватает секунды упреждения и около мегабайта памяти.
    orch.track.plan.lead_positions    = by_time;
    const uint16_t prefetch_positions = by_time > player::load::kPrefetchOrderPositions ? by_time : player::load::kPrefetchOrderPositions;
    // Массивы плана - в loader_scratch_buffer: разбор кончился, до
    // close_session_source он принадлежит плану. Прицеплены ещё до
    // фазы A, которая план и собрала.
    const uint32_t plan_started_us = platform::mono_us();
    // План собран проходом длительности - остаётся поделить его на
    // префетч и хвост. Проход был неполным - плана нет, идём
    // обходом по order: он не смотрит переходы, зато не зависит от
    // того, докуда дошёл секвенсор.
    const player::load::PlaybackPlan plan =
        orch.track.load_result.plan_usable
            ? player::load::plan_split_prefetch(player::state::g_song, orch.track.plan.plan_indices, orch.track.load_result.plan_count,
                                                orch.track.plan.plan_first_use, prefetch_positions, orch.pending_load_order)
            : player::load::plan_playback_order(player::state::g_song, player::state::g_track_memory.psram, orch.track.plan.plan_indices,
                                                player::load::kProgressiveSamplesMax, orch.track.plan.plan_last_use, orch.pending_load_order,
                                                prefetch_positions, orch.track.plan.plan_first_use);
    const uint32_t plan_ms     = (platform::mono_us() - plan_started_us) / 1000u;
    orch.track.plan.plan_count = plan.count;
    orch.track.plan.plan_next  = 0;
    player::load::progressive_plan_changed(orch.track.plan);
    publish_load_progress(orch);
    const uint32_t prefetch_started_us = platform::mono_us();
    const uint16_t failed_before       = orch.track.plan.plan_failed;
    while (orch.track.plan.plan_next < plan.prefetch_count && load_next_planned_sample(orch, /*prefetch=*/true)) {
    }
    log_prefetch(orch, PrefetchReport{plan.prefetch_count, prefetch_positions, (platform::mono_us() - prefetch_started_us) / 1000u,
                                      static_cast<uint16_t>(orch.track.plan.plan_failed - failed_before), teardown_wait_ms, plan_ms});
}

// Сэмплов больше, чем помещается в план, - грузится всё до старта звука,
// по индексам подряд и только PCM: повторный run_session_load заставил бы
// хост читать файл с начала. Такое бывает у XM (до 128 инструментов по 16
// сэмплов) и у .mid, где сэмплы идут из банка. Сброс хоста обрывает цикл.
SOUNDSINTH_ALWAYS_INLINE void load_all_unplanned(SessionOrchestrator& orch) {
    debug_logf("progressive loading disabled: samples %u > %u\n", player::state::g_song.sample_count, player::load::kProgressiveSamplesMax);
    UnplannedFailures fails;
    for (uint16_t i = 0; i < player::state::g_song.sample_count && !orch.reset_by_host; ++i) {
        const char* reason = nullptr;
        if (!player::load::load_track_sample(orch.track.load_result.format, orch.current_bus_source->as_byte_source(), player::state::g_track_memory,
                                             player::state::g_song, i, &reason)) {
            if (fails.count++ == 0) {
                fails.first        = i;
                fails.first_reason = reason;
            }
        }
    }
    if (fails.count != 0) log_unplanned_failures(fails, player::state::g_song.sample_count);
}

// Неудача (нераспознанный или битый файл) или сброс посреди загрузки -
// сессия закрывается без SESSION_READY; об отказе хосту говорит состояние
// Failed в кадре позиции, причина - только в журнале. Прервано - не отказ, в
// отчёт не попадает.
SOUNDSINTH_ALWAYS_INLINE void close_failed_session(SessionOrchestrator& orch) {
    orch.playing = false;
    if (orch.reset_by_host || (orch.current_bus_source != nullptr && orch.current_bus_source->aborted())) {
        // Сброс посреди чтения закрывает источник, загрузчик получает
        // короткое чтение и говорит "file truncated", хотя файл целый.
        debug_logf("load interrupted by a track change (len=%" PRIu32 ") - not a failure\n", orch.pending_file_length);
        // После RESET хоста протокол уже сброшен; после сброса машины его сбросит
        // RESET следующей программы хоста.
        close_session_source(orch);
        return;
    }
    report_load_failure(orch);
    // Числа .mid и при отказе: по ним видно, где загрузка встала - на слоях,
    // на арене или на зоне паттернов. Признаки *_known говорят, докуда дошло.
#if SOUNDSINTH_WITH_MIDI
    if (soundsinth::midi::last_load_stats().layers_known) log_midi_stats();
#endif
    orch.link_reported = true;
    close_session_source(orch);
    orch.protocol.end_session();
    // После end_session(): он сбрасывает несданную телеметрию.
    orch.protocol.set_position(0, 0, protocol::PlaybackState::Failed);
}

} // namespace

SOUNDSINTH_NOINLINE void close_session_source(SessionOrchestrator& orch) {
    if (orch.current_bus_source != nullptr) {
        orch.current_bus_source->~BusByteSource();
        orch.current_bus_source = nullptr;
    }
    orch.track = SessionOrchestrator::Track{};
}

// Раз на трек и сама зовёт только флеш (разбор, загрузчик, снос движка):
// во флеше, а не встроенной в цикл Core1.
// Песня (трекер, .mid): разбор, план и префетч. Ни один загрузчик песен
// формат не узнал - модуль чипа внутри файла (песня с проигрывателем Z80),
// track - его поток. Сброс хоста посреди - без следующих шагов; итог
// проверяет вызывающий. false - отказ.
SOUNDSINTH_ALWAYS_INLINE bool load_song_or_embedded(SessionOrchestrator& orch, uint32_t teardown_wait_ms, soundsinth::audio::StreamTrack*& track) {
    if (!phase_a_parse(orch)) {
        if (orch.track.load_result.format != player::load::TrackFormat::None || orch.reset_by_host) return false;
        track = load_embedded_chiptune(orch);
        return track != nullptr;
    }
    if (orch.reset_by_host) return true;
    if (player::state::g_song.sample_count <= player::load::kProgressiveSamplesMax) {
        plan_and_prefetch(orch, teardown_wait_ms);
    } else {
        load_all_unplanned(orch);
    }
    return true;
}

SOUNDSINTH_NOINLINE bool run_session(SessionOrchestrator& orch) {
    // Метаданные прошлого трека читают его файл: до загрузки нового - снять.
    orch.protocol.set_track_meta(nullptr, nullptr);
    orch.session_pending = false;
    orch.reset_by_host   = false;
    player::state::set_meter_wanted((orch.telemetry & (protocol::HostProtocol::kTelemetryVu | protocol::HostProtocol::kTelemetrySpectrum)) != 0);
    // Итог связи прошлой сессии, если она кончилась раньше конца плана или шла без плана.
    if (!orch.link_reported) {
        log_session_link(orch.protocol.previous_session_counters(), "previous session");
    }
    orch.link_reported = false;

    // Прошлая сессия и её недогруженный хвост закрываются до
    // track_memory_reset_for_new_track внутри run_session_load.
    close_session_source(orch);
    // Сброс от хоста уже попросил снести движок, но Core0 делает это не
    // мгновенно: загрузка ждёт сноса, пока шина обслуживается.
    g_core1_phase.store(Core1Phase::TeardownWait, std::memory_order_relaxed);
    const uint32_t teardown_wait_started_us = platform::mono_us();
    player::state::track_load_begin(&serve_and_wait, &orch);
    const uint32_t teardown_wait_ms = (platform::mono_us() - teardown_wait_started_us) / 1000u;
    g_core1_phase.store(Core1Phase::Load, std::memory_order_relaxed);
    // Трек через протокол платы - плееру GS мегабайт больше не нужен.
    gs::bridge_release_buffer();
    orch.current_bus_source = new (orch.bus_source_storage) protocol::BusByteSource(orch.protocol, orch.pending_file_length, &serve_and_wait, &orch);
    // Сброс, пришедший, пока track_load_begin ждал сноса, источника ещё не
    // застал: без этого фаза A ждала бы окна от ушедшего хоста до
    // следующего сброса.
    if (orch.reset_by_host) orch.current_bus_source->on_reset();

    soundsinth::audio::StreamTrack* track = nullptr;
    bool ok                               = false;
    const FileKind kind                   = session_file_kind(orch);
    if (kind != FileKind::Song) {
        track = load_stream(orch, kind);
        ok    = track != nullptr;
    } else {
        ok = load_song_or_embedded(orch, teardown_wait_ms, track);
    }

    // Движок собирается только по смене поколения ниже: снятый запрет без
    // неё ничего не собирает, и при отказе тоже.
    player::state::track_load_end();
    if (ok && !orch.reset_by_host) {
        // Фаза D - старт звука. Хвост плана догружается фоном во внешнем цикле.
        // Сброса кэша XIP нет: движок читает сэмплы тем же кэшем.
        player::state::publish_loaded_track(orch.track.load_result.total_frames, track, orch.track.end_fade);
        orch.protocol.mark_session_ready();
        orch.playing = true;
        return true;
    }
    close_failed_session(orch);
    return false;
}

} // namespace machine
