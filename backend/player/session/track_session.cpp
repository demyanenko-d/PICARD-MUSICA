// SPDX-License-Identifier: MIT
// Сеанс трека: загрузка по фазам (разбор, план, префетч), старт звука,
// фоновая догрузка по плану, конец трека.

#include "player/session/track_session.h"

#include <cinttypes>
#include <new>
#include <type_traits>

#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "core/config.h" // SOUNDSINTH_END_FADE_SECONDS
#include "core/midi/midi.h"
#include "core/sample_rate.h"

#include "player/base/config.h" // SOUNDSINTH_MIDI_PREFETCH_SECONDS
#include "player/live/live_session.h"
#include "player/load/start_gate.h"
#include "player/state/playback.h"
#include "player/state/telemetry.h"
#include "player/state/track.h"

namespace player::session {

State g_session;

void refresh_flags() {
    const load::TrackFormat f      = g_session.track.load_result.format;
    detail::g_track_flags.has_plan = g_session.track.plan.plan_count != 0;
    detail::g_track_flags.needs_source =
        f != load::TrackFormat::Midi && f != load::TrackFormat::Chiptune && (f != load::TrackFormat::Vgm || g_session.track.vgm_loading != nullptr);
}

namespace {

using soundsinth::kSampleRateHz;
constexpr uint32_t kEndFadeFrames = SOUNDSINTH_END_FADE_SECONDS * kSampleRateHz;
constexpr uint16_t kEvictLogStep  = 64;

// Шаг повторного прохода по плану - не чаще: 4 записи плана за шаг, план
// до 810 записей - полный круг около 4 с, а упреждение у .mid 10 с.
constexpr uint32_t kRescanIntervalUs = 20000;

// Потоки сэмплов читает код трекеров: без него в сборке их нет.
constexpr bool kWithStreams = SOUNDSINTH_WITH_TRACKER;

// Загрузка сэмпла idx из источника трека - для progressive_load_next.
bool load_planned_sample(void*, uint16_t idx, const char** reason_out) {
    // Флаг только для диагностики: попадают ли заминки ровно в окно
    // загрузки. Вокруг самой загрузки: шаг Waiting (при тесной памяти у .mid
    // - на каждом проходе цикла) ничего не грузит.
    player::set_background_loading(true);
    Track& t = g_session.track;
    if constexpr (kWithStreams) {
        if (load::stream_worth(t.streams, t.plan.use_map, idx)) {
            const bool opened = soundsinth::tracker::stream_open(*t.streams.free_slot(), state::g_track_memory, state::g_song, idx, reason_out);
            player::set_background_loading(false);
            if (opened) {
                ++t.streams.opened;
                t.streams.busy = true;
            }
            return opened;
        }
    }
    const bool ok = load::load_track_sample(g_session.track.load_result.format, g_session.req->src, state::g_track_memory, state::g_song, idx, reason_out);
    player::set_background_loading(false);
    // Вернувшийся после вытеснения срока первой ноты не имеет.
    if (ok && t.streams.enabled && t.plan.evicted == 0) {
        t.streams.note_late(state::g_playback_frames.load(std::memory_order_relaxed), t.plan.use_map.timing[idx].first_frame, t.streams.late_whole);
    }
    return ok;
}

// Очередной кусок потока s; сбой - в журнал, недогруженное остаётся тишиной.
void step_stream(soundsinth::tracker::SampleStream& s) {
    const char* reason     = nullptr;
    load::SampleStreams& t = g_session.track.streams;
    t.note_late(state::g_playback_frames.load(std::memory_order_relaxed), t.due_frame, t.late);
    player::set_background_loading(true);
    bool ok = false;
    if constexpr (kWithStreams) ok = soundsinth::tracker::stream_step(s, g_session.req->src, state::g_track_memory, state::g_song, &reason);
    player::set_background_loading(false);
    if (ok) return;
    ++g_session.track.plan.plan_failed;
    log_load_failure(s.sample_index, reason);
}

// Конец плана - один раз, когда очередь пройдена и потоки дописаны.
SOUNDSINTH_NOINLINE void report_plan_end() {
    Track& t = g_session.track;
    if (t.plan_reported || t.plan.plan_next < t.plan.plan_count || t.streams.busy) return;
    t.plan_reported = true;
    finish_plan();
}

// Кусок самого срочного потока. false - срочнее следующий сэмпл плана.
SOUNDSINTH_NOINLINE bool step_streams() {
    Track& t                             = g_session.track;
    soundsinth::tracker::SampleStream* s = load::stream_due(t.streams, t.plan, state::g_song);
    if (s == nullptr) return false;
    step_stream(*s);
    t.streams.busy = t.streams.any();
    report_plan_end();
    return true;
}

// Шаги загрузки встроены в track_load (SOUNDSINTH_ALWAYS_INLINE): под
// phase_a_parse лежит run_session_load - самый глубокий путь стека Core1,
// лишний кадр между ними нежелателен.

// Фаза A - метаданные без PCM и план. Буфер загрузчика к этому моменту
// свободен. false - файл не распознан или битый.
SOUNDSINTH_ALWAYS_INLINE bool phase_a_parse() {
    Track& t = g_session.track;
    load::progressive_attach_plan(t.plan, reinterpret_cast<uint16_t*>(state::g_track_memory.loader_scratch_buffer));
    const uint32_t started_us = platform::mono_us();
    const bool ok =
        load::run_session_load(g_session.req->src, state::g_track_memory, state::g_song, t.load_result, /*metadata_only=*/true, t.plan.arrays, &t.plan.use_map);
    if (!ok) return false;
    // Затухание перед концом: последние секунды, у короткого трека - не
    // больше четверти. Длина не продлевается: возвратом к пройденной строке
    // кончается почти любая песня, и за концом звучало бы её начало.
    if (const uint32_t total = t.load_result.total_frames; total != 0) {
        t.end_fade = total / 4u < kEndFadeFrames ? total / 4u : kEndFadeFrames;
    }
    TrackMeta m;
    m.format       = t.load_result.format;
    m.total_frames = t.load_result.total_frames;
    m.file_song    = &state::g_song;
    m.song         = &state::g_song;
    publish_meta(m);
    log_duration((platform::mono_us() - started_us) / 1000u);
    if (t.load_result.format == load::TrackFormat::Midi) {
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
SOUNDSINTH_ALWAYS_INLINE uint16_t midi_positions_by_time() {
#if SOUNDSINTH_MIDI_PREFETCH_SECONDS && SOUNDSINTH_WITH_MIDI
    if (g_session.track.load_result.format == load::TrackFormat::Midi) {
        return soundsinth::midi::order_positions_in_frames(SOUNDSINTH_MIDI_PREFETCH_SECONDS * kSampleRateHz);
    }
#endif
    return 0;
}

// Фаза B - план, фаза C - префетч: сэмплы первых позиций, остальное фоном
// под звук. Брошенную по дороге загрузку видит g_session.aborted.
SOUNDSINTH_ALWAYS_INLINE void plan_and_prefetch(uint32_t teardown_wait_ms) {
    Track& t               = g_session.track;
    const uint16_t by_time = midi_positions_by_time();
    // Это же упреждение фоновой догрузки. Только для .mid: у трекерных
    // подкачка не мерена. Замер на 114499 файлах при 200 КБ/с - девяти из
    // десяти хватает секунды упреждения и около мегабайта памяти.
    t.plan.lead_positions             = by_time;
    const uint16_t prefetch_positions = by_time > load::kPrefetchOrderPositions ? by_time : load::kPrefetchOrderPositions;
    // Массивы плана - в loader_scratch_buffer: разбор кончился, до
    // track_close он принадлежит плану. Прицеплены ещё до фазы A, которая
    // план и собрала.
    const uint32_t plan_started_us = platform::mono_us();
    // План собран проходом длительности - остаётся поделить его на
    // префетч и хвост. Проход был неполным - плана нет, идём
    // обходом по order: он не смотрит переходы, зато не зависит от
    // того, докуда дошёл секвенсор.
    const load::PlaybackPlan plan =
        t.load_result.plan_usable ? load::plan_split_prefetch(state::g_song, t.plan.arrays.indices, t.load_result.plan_count, t.plan.arrays.first_use,
                                                              prefetch_positions, g_session.req->order)
                                  : load::plan_playback_order(state::g_song, state::g_track_memory.psram, t.plan.arrays.indices, load::kProgressiveSamplesMax,
                                                              t.plan.arrays.last_use, g_session.req->order, prefetch_positions, t.plan.arrays.first_use);
    const uint32_t plan_ms = (platform::mono_us() - plan_started_us) / 1000u;
    t.plan.plan_count      = plan.count;
    t.plan.plan_next       = 0;
    load::progressive_plan_changed(t.plan);
    publish_load_progress();
    const uint32_t prefetch_started_us = platform::mono_us();
    const uint16_t failed_before       = t.plan.plan_failed;
    // Источник, который читает по порядку файла, раньше нужного сэмпла тянет
    // ненужные: ждать сверх первых позиций ему невыгодно.
    const bool by_playback = g_session.req->order == load::LoadOrder::ByPlayback;
    t.plan.streams         = &t.streams;
    t.streams.enabled      = by_playback && t.plan.use_map.timing != nullptr;
    load::StartGate gate{plan.prefetch_count, by_playback};
    uint32_t elapsed_us = 0;
    while (!load::start_ready(gate, t.plan, t.streams, state::g_song, state::g_track_memory.psram, elapsed_us) && load_next_planned_sample(/*prefetch=*/true)) {
        elapsed_us = platform::mono_us() - prefetch_started_us;
    }
    log_prefetch(PrefetchReport{t.plan.plan_next, prefetch_positions, elapsed_us / 1000u, static_cast<uint16_t>(t.plan.plan_failed - failed_before),
                                teardown_wait_ms, plan_ms});
    if (t.plan.use_map.timing != nullptr) log_start(plan.prefetch_count, gate.loaded_bytes, load::start_forecast(gate, elapsed_us));
}

// Сэмплов больше, чем помещается в план, - грузится всё до старта звука,
// по индексам подряд и только PCM: повторный run_session_load заставил бы
// источник читать файл с начала. Такое бывает у XM (до 128 инструментов по
// 16 сэмплов) и у .mid, где сэмплы идут из банка. track_abort обрывает цикл.
SOUNDSINTH_ALWAYS_INLINE void load_all_unplanned() {
    debug_logf("progressive loading disabled: samples %u > %u\n", state::g_song.sample_count, load::kProgressiveSamplesMax);
    UnplannedFailures fails;
    for (uint16_t i = 0; i < state::g_song.sample_count && !g_session.aborted; ++i) {
        const char* reason = nullptr;
        if (!load::load_track_sample(g_session.track.load_result.format, g_session.req->src, state::g_track_memory, state::g_song, i, &reason)) {
            if (fails.count++ == 0) {
                fails.first        = i;
                fails.first_reason = reason;
            }
        }
    }
    if (fails.count != 0) log_unplanned_failures(fails, state::g_song.sample_count);
}

// Неудача (нераспознанный или битый файл) или обрыв посреди загрузки. Об
// отказе клиент узнаёт по Failed, причина - только в журнале. Прервано - не
// отказ, в отчёт не попадает.
SOUNDSINTH_ALWAYS_INLINE LoadOutcome close_failed() {
    detail::g_track_flags.playing = false;
    if (g_session.aborted || (g_session.open && source_aborted())) {
        // Сброс посреди чтения закрывает источник, загрузчик получает
        // короткое чтение и говорит "file truncated", хотя файл целый.
        debug_logf("load interrupted by a track change (len=%" PRIu32 ") - not a failure\n", g_session.req->length);
        track_close();
        return LoadOutcome::Interrupted;
    }
    report_load_failure();
    // Числа .mid и при отказе: по ним видно, где загрузка встала - на слоях,
    // на арене или на зоне паттернов. Признаки *_known говорят, докуда дошло.
#if SOUNDSINTH_WITH_MIDI
    if (soundsinth::midi::last_load_stats().layers_known) log_midi_stats();
#endif
    track_close();
    return LoadOutcome::Failed;
}

// Песня (трекер, .mid): разбор, план и префетч. Ни один загрузчик песен
// формат не узнал - модуль чипа внутри файла (песня с проигрывателем Z80),
// track - его поток. track_abort посреди - без следующих шагов; итог
// проверяет вызывающий. false - отказ.
SOUNDSINTH_ALWAYS_INLINE bool load_song_or_embedded(uint32_t teardown_wait_ms, soundsinth::audio::StreamTrack*& track) {
    if (!phase_a_parse()) {
        if (g_session.track.load_result.format != load::TrackFormat::None || g_session.aborted) return false;
        track = load_embedded_chiptune();
        return track != nullptr;
    }
    if (g_session.aborted) return true;
    if (state::g_song.sample_count <= load::kProgressiveSamplesMax) {
        plan_and_prefetch(teardown_wait_ms);
    } else {
        load_all_unplanned();
    }
    return true;
}

} // namespace

void publish_load_progress() {
    const load::ProgressiveLoader& p = g_session.track.plan;
    publish_progress(p.plan_count, static_cast<uint16_t>(p.plan_count - p.plan_next), p.plan_next);
}

void publish_meta(const TrackMeta& m) {
    const TrackClient& c = g_session.req->client;
    if (c.meta != nullptr) c.meta(c.user, m);
}

void publish_progress(uint16_t all, uint16_t left, uint16_t done) {
    const TrackClient& c = g_session.req->client;
    if (c.progress != nullptr) c.progress(c.user, all, left, done);
}

void serve_long_work(void*) {
    util::serve_long_work();
}

bool SOUNDSINTH_HOT_PATH(load_next_planned_sample)(bool prefetch) {
    Track& t                    = g_session.track;
    load::ProgressiveLoader& pl = t.plan;
    if (pl.plan_count == 0 || !g_session.open) return false;
    // Загрузку бросили: track_abort или обрыв источника (ожидание окна оборвано).
    if (g_session.aborted || source_aborted()) return false;
    if (t.streams.busy && step_streams()) return true;
    // Очередь пройдена - дальше только повторный проход. Не было ни
    // вытеснения, ни отказа - возвращать нечего, и шаг кончается здесь, в
    // SRAM, без захода в загрузчик во флеше. Иначе - не чаще раза в
    // kRescanIntervalUs: на витке Core1 шаг иначе крутился бы постоянно.
    if (pl.plan_next >= pl.plan_count) {
        if (pl.evicted == 0 && pl.plan_failed == 0) return false;
        const uint32_t now_us = platform::mono_us();
        if (now_us - t.last_rescan_us < kRescanIntervalUs) return false;
        t.last_rescan_us = now_us;
    }

    const uint16_t pos = state::g_order_pos.load(std::memory_order_acquire);
    pl.no_eviction     = prefetch || load::progressive_eviction_blocked(t.load_result.duration.position_goes_back, t.load_result.total_frames,
                                                                        state::g_playback_frames.load(std::memory_order_relaxed));
    const load::SamplesInUse in_use{state::g_samples_in_use, state::kSamplesInUseBits};
    const uint16_t evicted_before    = pl.evicted;
    uint16_t idx                     = 0;
    const char* reason               = nullptr;
    const uint32_t step_started_us   = platform::mono_us();
    const load::ProgressiveStep step = load::progressive_load_next(pl, state::g_track_memory, pos, in_use, &load_planned_sample, nullptr, &idx, &reason);
    // Весь шаг - один оборот внешнего цикла: всё это время стоят проверка
    // "доиграл" и позиция клиенту.
    const uint32_t step_us = platform::mono_us() - step_started_us;
    if (step_us > t.longest_step_us) {
        t.longest_step_us     = step_us;
        t.longest_step_sample = idx;
    }
    if (step == load::ProgressiveStep::Waiting || step == load::ProgressiveStep::Done) {
        return false;
    }

    publish_load_progress();
    if (pl.evicted != evicted_before && (evicted_before == 0 || pl.evicted / kEvictLogStep != evicted_before / kEvictLogStep)) {
        log_evictions(pos);
    }
    if (step == load::ProgressiveStep::Failed) log_load_failure(idx, reason);
    report_plan_end();
    return true;
}

// Конец трека: клиенту и строка журнала. Почему кончился - с числами.
// "Загрузился и сразу уехал на следующий" одинаково выглядит для двух
// причин: секвенсор объявил файл вырожденным, или длительность посчиталась
// нулём и played >= total сработало сразу.
SOUNDSINTH_NOINLINE void notify_ended(uint32_t played, bool song_ended) {
    Track& t             = g_session.track;
    t.ended_notified     = true;
    const TrackClient& c = g_session.req->client;
    if (c.ended != nullptr) c.ended(c.user, played);
    debug_logf("track ended: %s, played %" PRIu32 " s of %" PRIu32 " s, t=%" PRIu32 " ms\n", song_ended ? "sequencer declared the end" : "full duration played",
               played / kSampleRateHz, t.load_result.total_frames / kSampleRateHz, platform::mono_ms());
    // Итог догрузки за трек: строка evict: идёт не на каждом вытеснении.
    const load::ProgressiveLoader& pl = t.plan;
    if (pl.plan_count != 0) {
        debug_logf("plan: evicted %u, reloaded %u, rescan failed %u, failed %u, capped %u\n", pl.evicted, pl.reloaded, pl.rescan_failed, pl.plan_failed,
                   pl.evict_capped);
    }
}

} // namespace player::session

namespace player {

using session::g_session;

detail::TrackFlags detail::g_track_flags;

// Раз на трек и сама зовёт только флеш (разбор, загрузчик, снос движка):
// во флеше, а не встроенной в цикл Core1.
SOUNDSINTH_NOINLINE uint32_t track_begin(util::ServiceFn wait, void* user) {
    // Прошлый трек и его недогруженный хвост закрываются до
    // track_memory_reset_for_new_track внутри run_session_load.
    track_close();
    g_session.aborted = false;
    // Сброс клиента уже попросил снести движок, но звук делает это не
    // мгновенно: загрузка ждёт сноса, пока клиент обслуживает своё.
    const uint32_t started_us = platform::mono_us();
    state::track_load_begin(wait, user);
    return (platform::mono_us() - started_us) / 1000u;
}

SOUNDSINTH_NOINLINE LoadOutcome track_load(const TrackRequest& r, uint32_t teardown_ms) {
    g_session.req  = &r;
    g_session.open = true;

    soundsinth::audio::StreamTrack* track = nullptr;
    bool ok                               = false;
    const session::FileKind kind          = session::file_kind();
    if (kind != session::FileKind::Song) {
        track = session::load_stream(kind);
        ok    = track != nullptr;
    } else {
        ok = session::load_song_or_embedded(teardown_ms, track);
    }

    // Движок собирается только по смене поколения ниже: снятый запрет без
    // неё ничего не собирает, и при отказе тоже.
    state::track_load_end();
    if (ok && !g_session.aborted) {
        // Фаза D - старт звука. Хвост плана догружается фоновым шагом.
        // Сброса кэша XIP нет: движок читает сэмплы тем же кэшем.
        state::publish_loaded_track(g_session.track.load_result.total_frames, track, g_session.track.end_fade);
        detail::g_track_flags.playing = true;
        session::refresh_flags();
        return LoadOutcome::Playing;
    }
    return session::close_failed();
}

void track_abort() {
    g_session.aborted             = true;
    detail::g_track_flags.playing = false;
    // Клиент от трека ушёл. Безусловно, даже без следующего трека (ESC тоже
    // глушит звук).
    state::forget_built_track();
}

// Трек снят плеером GS или живым MIDI: план и фоновая догрузка
// закрываются, клиент о закрытии не узнаёт (ended не приходит) - без строки
// это в журнале не отличить от залипания. who - кто снял.
SOUNDSINTH_NOINLINE void track_drop(const char* who) {
    debug_logf("session: board track dropped by %s, loaded %u of %u, t=%" PRIu32 " ms\n", who, g_session.track.plan.plan_next, g_session.track.plan.plan_count,
               platform::mono_ms());
    track_close();
    detail::g_track_flags.playing = false;
}

SOUNDSINTH_NOINLINE void track_close() {
    session::log_streams();
    g_session.open                = false;
    detail::g_track_flags.playing = false;
    // На месте: копии состояния на стеке Core1 нет, а упаковщик потока не присваивается.
    static_assert(std::is_trivially_destructible_v<session::Track>, "Track is constructed over the previous one");
    new (&g_session.track) session::Track();
    session::refresh_flags();
}

uint32_t track_total_frames() {
    return g_session.track.load_result.total_frames;
}

bool SOUNDSINTH_HOT_PATH(track_step)() {
    return g_session.track.needs_feed() ? session::stream_feed() : session::load_next_planned_sample();
}

// Ended один раз - по g_song_ended или длительности: иначе трек идёт по
// кругу и клиент не уходит дальше. В живом режиме конца нет: длина - от
// снятого файла, а признак конца глушил бы живой сеанс до следующего трека.
bool SOUNDSINTH_HOT_PATH(track_poll_end)() {
    const uint32_t played = state::g_playback_frames.load(std::memory_order_relaxed);
    const bool song_ended = state::g_song_ended.load(std::memory_order_relaxed);
    const uint32_t total  = g_session.track.load_result.total_frames;
    const bool finished   = !live::session_active() && (song_ended || (total > 0 && played >= total));
    if (!finished) return false;
    // Сначала заглушить выход, потом сообщить: секвенсор уже ушёл на
    // restart_position и играет трек второй раз, начало слышно поверх
    // затихающего конца, пока клиент не закроется.
    state::mark_playback_finished();
    if (!g_session.track.ended_notified) session::notify_ended(played, song_ended);
    return true;
}

// Живой режим снял файловый трек: ended сразу, пока кадры сравнимы с длиной
// файла. После выхода g_playback_frames - от живого движка, конец не
// наступит или придёт с чужим временем.
void track_taken_by_live() {
    if (!g_session.track.ended_notified) session::notify_ended(state::g_playback_frames.load(std::memory_order_relaxed), false);
    detail::g_track_flags.playing            = false;
    g_session.track.load_result.total_frames = 0;
}

} // namespace player
