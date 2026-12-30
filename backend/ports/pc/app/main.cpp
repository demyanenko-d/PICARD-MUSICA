// SPDX-License-Identifier: MIT
// ПК-плеер: задача FreeRTOS по ключам командной строки - загрузка трека,
// рендер в WAV или вывод на звуковую карту, сводки.
#include <chrono>
#include <cmath> // до <windows.h>: иначе его макросы ломают corecrt_math.h
#include <cstdio>
#include <cstdlib>
#include <new>
#include <vector>

#include <windows.h>

#include "FreeRTOS.h"
#include "task.h"

#include "core/io/memory_byte_source.h"
#include "core/sequencer/song_duration.h"
#include "core/sequencer/tracker_engine.h"

#include "app.h"
#include "board_load.h"
#include "sine_source.h"

namespace pc::app {

namespace {

// --trace-rows: строка печатается перед куском, на котором она началась.
struct RowTrace {
    soundsinth::engine::TrackerEngine* engine = nullptr;
    uint32_t frames                           = 0;
    uint32_t last                             = 0xffffffffu;
};
void row_trace_block(void* user, uint32_t frames) {
    auto& t                                 = *static_cast<RowTrace*>(user);
    const soundsinth::engine::PlayState& ps = t.engine->play_state();
    const uint32_t key                      = (static_cast<uint32_t>(ps.order_pos) << 16) | ps.row;
    if (key != t.last) {
        std::printf("row %.4f %u %u %u\n", static_cast<double>(t.frames) / soundsinth::engine::kSampleRateHz, static_cast<unsigned>(ps.order_pos),
                    static_cast<unsigned>(ps.pattern_idx), static_cast<unsigned>(ps.row));
        t.last = key;
    }
    t.frames += frames;
}

// --then ФАЙЛ: первый трек играет 5 с через шину и сносится как на плате,
// дальше --play-file указывает на второй.
void play_then_first(AppArgs* args, std::vector<uint8_t>& file_bytes, soundsinth::memory::TrackMemory& mem, soundsinth::model::Song& song,
                     soundsinth::audio::MixBus& bus) {
    const char* error = nullptr;
    if (!load_song(args->play_file_path, file_bytes, mem, song, &error)) {
        std::fprintf(stderr, "--then: cannot load %s: %s\n", args->play_file_path, error ? error : "?");
        std::exit(1);
    }
    auto* first = new soundsinth::engine::TrackerEngine(song, mem, g_mod_pan, g_mod_steps);
    bus_attach_track(bus, *first, song, *args);
    static int16_t discard[SOUNDSINTH_AUDIO_BUFFER_FRAMES * 2];
    constexpr uint32_t kFirstTrackFrames = 5u * kSampleRate;
    for (uint32_t done = 0; done < kFirstTrackFrames; done += SOUNDSINTH_AUDIO_BUFFER_FRAMES) {
        bus.render(discard, SOUNDSINTH_AUDIO_BUFFER_FRAMES);
    }
    // Снос как у teardown_engine платы: затухание за буфер, снятие
    // источника, деструктор движка; память и Song - как у run_session_load.
    bus.fade_out();
    bus.render(discard, SOUNDSINTH_AUDIO_BUFFER_FRAMES);
    bus.remove_source(first->as_sound_source());
    delete first;
    soundsinth::memory::track_memory_reset_for_new_track(mem);
    new (&song) soundsinth::model::Song();
    std::printf("--then: %s played for 5 s, now %s in the same memory\n", args->play_file_path, args->then_path);
    args->play_file_path = args->then_path;
}

// Форматы мимо трекерного движка: играют сами и завершают процесс.
void play_stream_formats(const AppArgs* args, soundsinth::memory::TrackMemory& mem, soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool) {
    const char* p = args->play_file_path;
    if (ends_with_ci(p, ".vgm") || ends_with_ci(p, ".vgz")) play_vgm(args, mem, bus, pool);
    if (ends_with_ci(p, ".mp3")) play_mp3(args, mem, bus, pool);
    if (ends_with_ci(p, ".pt3") || ends_with_ci(p, ".cop") || ends_with_ci(p, ".saa") || ends_with_ci(p, ".tfd") || ends_with_ci(p, ".tfc") ||
        ends_with_ci(p, ".psg") || ends_with_ci(p, ".ym") || ends_with_ci(p, ".vtx") || ends_with_ci(p, ".ayc") || ends_with_ci(p, ".ay") ||
        ends_with_ci(p, ".kss") || ends_with_ci(p, ".sap") || ends_with_ci(p, ".sndh") || ends_with_ci(p, ".nsf") || ends_with_ci(p, ".nsfe") ||
        ends_with_ci(p, ".s98") || ends_with_ci(p, ".sid")) {
        play_chiptune(args, mem, bus, pool, false);
    }
    // Файл из образа TR-DOS и прочие без своего расширения.
    if (song_format_from_extension(p) == SongFormat::Unknown) play_chiptune(args, mem, bus, pool, true);
}

// Метаданные без PCM, потом сэмплы по плану - тот же порядок, что на
// плате. Иначе дыра в планировщике на ПК не видна.
bool load_track(const AppArgs* args, std::vector<uint8_t>& file_bytes, soundsinth::memory::TrackMemory& mem, soundsinth::model::Song& song, BoardLoad& board,
                const char** error) {
    bool loaded =
        args->board_load ? board_prepare(args, file_bytes, mem, song, error, board) : load_song(args->play_file_path, file_bytes, mem, song, error, true);
    if (loaded && !args->board_load && !args->progressive) {
        const SongFormat fmt = song_format_from_extension(args->play_file_path);
        soundsinth::io::MemoryByteSource ssrc(file_bytes.data(), static_cast<uint32_t>(file_bytes.size()));
        uint16_t ok_count = 0, fail_count = 0;
        loaded = load_planned_samples(fmt, ssrc.as_byte_source(), mem, song, ok_count, fail_count);
        if (!loaded) *error = "format not supported by planned loading";
        if (fail_count != 0) {
            std::printf("plan: loaded %u samples, failed %u\n", (unsigned)ok_count, (unsigned)fail_count);
        }
    }
    return loaded;
}

// Единственная прикладная FreeRTOS-задача. Аргументы разбирает main;
// задача готовит кольцо/mixbus/тестовый источник и запускает нужный
// режим.
void app_main_task(void* pv_parameters) {
    auto* args = static_cast<AppArgs*>(pv_parameters);

    // Windows-порт FreeRTOS при старте планировщика ставит процессу класс
    // REALTIME: несколько рендеров подряд забирали машину целиком. Обычный
    // класс; порядок потоков порта внутри процесса (прерывания, таймер,
    // задачи) держится их собственными приоритетами.
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);

    if (args->list_image_path) {
        list_image(args->list_image_path);
        std::exit(0);
    }

    player::audio::BufferPool pool;

    soundsinth::audio::MixBus bus;

    // Если файл трека не задан, играет диагностический синус (им с самого
    // начала проверялся пайплайн audio_sink/mixbus/sdl_sink/wav_writer, не
    // убираем).
    pc::app::SineSource sine(440.0f, kSampleRate, 8000.0f); // ~-12 дБFS, безопасная тестовая громкость
    std::vector<uint8_t> file_bytes;
    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    if (args->psram_kb != 0) {
        soundsinth::memory::psram_set_track_bytes(mem->psram, args->psram_kb * 1024u);
        std::printf("track storage: %u KB (as on the board)\n", (unsigned)args->psram_kb);
    }
    soundsinth::model::Song song;
    soundsinth::engine::TrackerEngine* engine = nullptr;
    // Длительность рендера без --seconds - до сборки движка: у .mid
    // ревербератор занимает буфер сценариев, проход по треку затёр бы его.
    uint32_t song_frames = 0;
    soundsinth::engine::DurationStats dur;
    // --board-load: большая структура (план на 1024 сэмпла) - не на стеке задачи.
    static BoardLoad board;

    if (args->play_file_path) play_stream_formats(args, *mem, bus, pool);
    if (args->then_path && args->play_file_path) play_then_first(args, file_bytes, *mem, song, bus);

    if (args->play_file_path) {
        const char* error = nullptr;
        if (load_track(args, file_bytes, *mem, song, board, &error)) {
            const bool is_midi = song_format_from_extension(args->play_file_path) == SongFormat::Midi;
            if (args->progressive && !args->board_load && !is_midi) {
                // Трекерный загрузчик уже залил все сэмплы; префетч по плану -
                // путь банка .mid. Загрузку трекера как на плате даёт --board-load.
                std::printf("--prefetch-positions/--partial/--sample-report are .mid only, trackers: --board-load\n");
            }
            if (args->progressive && !args->board_load && is_midi) report_prefetch(*args, *mem, song);
            if (args->load_plan) report_load_plan(*args, *mem, song);
            if (args->linear_interp) song.quirks &= ~soundsinth::model::kQuirkHermiteInterpolation;
            if (args->hermite_interp) song.quirks |= soundsinth::model::kQuirkHermiteInterpolation;
            if (args->wav_path) {
                song_frames = soundsinth::engine::compute_song_total_frames(
                    song, mem->psram,
                    soundsinth::memory::scratch_take(mem->scratch, soundsinth::memory::Scratch::DurationPass, soundsinth::memory::kDurationPassBytes),
                    soundsinth::memory::kDurationPassBytes, &dur);
                soundsinth::memory::scratch_leave(mem->scratch, soundsinth::memory::Scratch::DurationPass);
            }
            engine = new soundsinth::engine::TrackerEngine(song, *mem, g_mod_pan, g_mod_steps);
            if (args->voice_cull) { // сброс голосов по модели загрузки, как на плате
                engine->set_voice_cull_enabled(true);
                engine->set_model_load_enabled(true);
            }
            if (args->board_load) engine->set_tick_observer(&board_tick_observer, &board);
            bus_attach_track(bus, *engine, song, *args);
            bus_apply_overrides(bus, *args, true);
            report_track(*args, *mem, song, is_midi);
        } else {
            std::fprintf(stderr, "could not load %s: %s - playing a test sine instead\n", args->play_file_path, error ? error : "unknown error");
            bus.add_source(sine.as_sound_source());
        }
    } else {
        bus.add_source(sine.as_sound_source());
    }

    if (args->wav_path) {
        // Без явного --seconds и с реальным файлом рендерим весь трек
        // (см. compute_song_total_frames), а не фиксированные 3/60 секунд.
        const uint32_t total_frames = (!args->seconds_explicit && engine) ? song_frames : static_cast<uint32_t>(args->seconds * kSampleRate);
        // Длительность трека печатается и при --seconds: сверка длин без рендера.
        if (engine) {
            std::printf("duration: %.3f s, rows %u, ticks %u, stop=%s (%u,%u)%s\n", static_cast<double>(song_frames) / kSampleRate, (unsigned)dur.rows,
                        (unsigned)dur.ticks, soundsinth::engine::duration_stop_name(dur.stop), (unsigned)dur.stop_order_pos, (unsigned)dur.stop_row,
                        dur.position_goes_back ? ", jumps backwards" : "");
        }
        const auto t0 = std::chrono::steady_clock::now();
        if (args->through_pool && !args->board_load) {
            render_through_pool(bus, pool, args->wav_path, total_frames);
        } else {
            if (args->through_pool) std::printf("--through-pool does not combine with --board-load, rendering directly\n");
            board.engine = engine;
            RowTrace trace;
            trace.engine = engine;
            if (args->trace_rows && engine && !args->board_load) {
                render_to_wav(bus, args->wav_path, total_frames, &row_trace_block, &trace);
            } else {
                render_to_wav(bus, args->wav_path, total_frames, (args->board_load && engine) ? &board_per_block : nullptr, &board);
            }
        }
        if (args->board_load && engine) board_report(board, *engine);
        const double render_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        report_render(bus, engine, total_frames, render_s);
        if (args->by_channel_dir && engine) render_by_channel(*args, bus, *mem, song, engine, total_frames);
    } else {
        play_live(bus, pool, args->seconds);
    }

    delete engine;
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;

    // FreeRTOS-задача не должна просто вернуться: Windows-симулятор не
    // рассчитан на штатный возврат из vTaskStartScheduler(), поэтому (как в
    // демо-программах этого порта) завершаем процесс явно.
    std::exit(0);
}

} // namespace

} // namespace pc::app

int main(int argc, char** argv) {
    static pc::app::AppArgs args;
    if (const int code = pc::app::parse_args(argc, argv, args); code >= 0) return code;

    xTaskCreate(pc::app::app_main_task, "app_main", 4096, &args, tskIDLE_PRIORITY + 1, nullptr);
    vTaskStartScheduler();

    // Недостижимо при нормальной работе - app_main_task сама завершает
    // процесс через std::exit().
    std::fprintf(stderr, "vTaskStartScheduler() returned unexpectedly\n");
    return 1;
}
