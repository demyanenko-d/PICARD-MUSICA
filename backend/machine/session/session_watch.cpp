// SPDX-License-Identifier: MIT
#include "machine/session/session_watch.h"

#include <cinttypes>
#include <cstdio>

#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/log.h"
#include "platform/log_rings.h"

#include "player/player.h"
#include "player/status.h"

namespace machine {

namespace {

// --- Застои, которых иначе в журнале не видно ---
//
// Трек "не доиграл никогда" (played стоит при playing) и стоящий Core0
// (обороты app_task стоят). Журнал обоих ядер выводит log_task на Core0,
// поэтому о Core0 - прямой печатью, не чаще раза в 10 с. Только основной
// поток Core1, не ISR.
constexpr uint32_t kStallUs       = 2000000;
constexpr uint32_t kStallRepeatUs = 10000000;

// Обороты app_task: стоят - Core0 встал.
struct Core0Watch {
    uint32_t loops         = 0;
    uint32_t loops_at_us   = 0;
    uint32_t busy_at_loops = 0;
    uint32_t reported_us   = 0;
    uint32_t checked_us    = 0; // когда в тело сторожа заходили прошлый раз
    bool stalled           = false;
};
Core0Watch s_core0;

// Строки о Core0 - во флеше: путь редкий, а сторож лежит в SRAM.
SOUNDSINTH_NOINLINE void log_core0_alive(uint32_t ms) {
    char m[64];
    std::snprintf(m, sizeof(m), "core0: alive again after %" PRIu32 " ms\n", ms);
    debug_log(m);
}

// Занятость рендера растёт вровень со временем - RenderTask не отдаёт
// ядро; стоит - Core0 встал (assert, отказ, отладчик).
SOUNDSINTH_NOINLINE void log_core0_stall(uint32_t ms, uint32_t busy_ms) {
    char m[96];
    std::snprintf(m, sizeof(m), "core0 stall %" PRIu32 " ms: busy +%" PRIu32 " ms, gen %" PRIu32 "/%" PRIu32 " alive %d\n", ms, busy_ms,
                  player::playback().song_generation.load(std::memory_order_relaxed), player::telemetry().engine_generation.load(std::memory_order_relaxed),
                  player::playback().engine_alive.load(std::memory_order_relaxed));
    platform::log_put_blocking(m);
}

// Сыгранные кадры: стоят при playing - трек не доиграет никогда.
struct PlaybackWatch {
    uint32_t played       = 0;
    uint32_t played_at_us = 0;
    bool stalled          = false;
    bool was_playing      = false;
    uint32_t generation   = 0;
    uint32_t watch_at_us  = 0; // когда в тело сторожа заходили прошлый раз
};
PlaybackWatch s_playback;

} // namespace

// Зовётся и из serve_and_wait: Core1 ждёт сноса движка в track_load_begin без
// срока, и стоящий Core0 должен быть виден и там.
SOUNDSINTH_NOINLINE void SOUNDSINTH_HOT_PATH(watch_core0)(uint32_t now) {
    Core0Watch& w = s_core0;
    // Не чаще четверти порога, как watch_playback: застой ловится с
    // точностью 0.5 с, на витке остаётся сравнение двух чисел.
    if (now - w.checked_us < kStallUs / 4u) return;
    w.checked_us         = now;
    const uint32_t loops = player::telemetry().app_task_loops.load(std::memory_order_relaxed);
    if (loops == 0) return; // app_task ещё не запущен (Core0 грузит банк и прочее)
    const uint32_t busy = player::telemetry().render_busy_us.load(std::memory_order_relaxed);
    if (loops != w.loops) {
        if (w.stalled) log_core0_alive((now - w.loops_at_us) / 1000u);
        w.loops         = loops;
        w.loops_at_us   = now;
        w.busy_at_loops = busy;
        w.stalled       = false;
        return;
    }
    if (now - w.loops_at_us < kStallUs) return;
    if (w.stalled && now - w.reported_us < kStallRepeatUs) return;
    log_core0_stall((now - w.loops_at_us) / 1000u, (busy - w.busy_at_loops) / 1000u);
    w.stalled     = true;
    w.reported_us = now;
}

namespace {

// Строка о застое - во флеше: путь редкий, а сторож лежит в SRAM.
SOUNDSINTH_NOINLINE void log_playback_stall(uint32_t played, uint32_t total) {
    debug_logf("playback stalled: played=%" PRIu32 " total=%" PRIu32 " gen=%" PRIu32 " built=%" PRIu32 " alive=%d load=%d\n", played, total,
               player::playback().song_generation.load(std::memory_order_relaxed), player::telemetry().engine_generation.load(std::memory_order_relaxed),
               player::playback().engine_alive.load(std::memory_order_relaxed), player::playback().load_in_progress.load(std::memory_order_relaxed));
}

} // namespace

// Причины застоя: движок не собран (поколение собранного отстаёт), рендер или
// app_task стоят, загрузка держит запрет.
SOUNDSINTH_NOINLINE void SOUNDSINTH_HOT_PATH(watch_playback)(uint32_t now) {
    PlaybackWatch& w = s_playback;
    // Не чаще четверти порога: сработать сторож может раз в kStallUs, а
    // зовут его на каждом витке, и тело - несколько атомарных загрузок с
    // ветвлением. На витке остаётся сравнение двух чисел.
    if (now - w.watch_at_us < kStallUs / 4u) return;
    w.watch_at_us         = now;
    const uint32_t played = player::playback().playback_frames.load(std::memory_order_relaxed);
    // Отсчёт - с начала игры нового трека: во время загрузки основной цикл не
    // крутится, и без этого застой отсчитывался бы от прошлого трека.
    const uint32_t gen = player::playback().song_generation.load(std::memory_order_relaxed);
    const bool playing = player::track_playing();
    const bool started = (playing && !w.was_playing) || gen != w.generation;
    w.was_playing      = playing;
    w.generation       = gen;
    // Пауза, перемотка и меню NMI (микшер заглушён, источники не зовутся)
    // останавливают позицию нарочно - это не застой. Отсчёт при этом
    // сдвигается, поэтому после снятия паузы сторож не объявит застоем
    // первые же секунды.
    const bool held = player::playback().playback_paused.load(std::memory_order_relaxed) ||
                      player::playback().seek_frames.load(std::memory_order_relaxed) != 0 || player::playback().muted.load(std::memory_order_relaxed);
    if (!playing || started || held || player::playback().playback_finished.load(std::memory_order_relaxed) || played != w.played) {
        if (w.stalled && played != w.played) debug_log("playback resumed\n");
        w.played       = played;
        w.played_at_us = now;
        w.stalled      = false;
        return;
    }
    if (w.stalled || now - w.played_at_us < kStallUs) return;
    log_playback_stall(played, player::track_total_frames());
    w.stalled = true;
}

} // namespace machine
