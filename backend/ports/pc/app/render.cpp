// SPDX-License-Identifier: MIT
// Шина трека и рендер: в WAV, на звуковую карту, по каналам.

#include <cstdio>
#include <filesystem>
#include <string>

#include "FreeRTOS.h"
#include "platform/clock.h"
#include "core/sequencer/tracker_engine.h"
#include "player/audio/render_task.h"
#include "pc/sdl_sink.h"
#include "pc/wav_writer.h"

#include "app.h"

namespace pc::app {

// Порог мягкого насыщения из --soft-knee поверх умолчания шины; без ключа
// не трогает.
void apply_soft_curve(soundsinth::audio::MixBus& bus, const AppArgs& args, bool verbose) {
    if (args.soft_knee <= 0.0) return;
    bus.set_soft_knee(static_cast<int32_t>(args.soft_knee * 32767.0));
    if (verbose) std::printf("soft clipping: knee at %.2f of full scale\n", args.soft_knee);
}

// режим.
// Авторегулировка шины по ключу --auto-volume: пики держит лимитер,
// компрессор остаётся только там, где его включает формат.
void bus_auto_volume(soundsinth::audio::MixBus& bus, bool format_limiter) {
    if (!g_auto_volume) return;
    bus.set_auto_volume(true);
    bus.set_limiter(true);
    if (!format_limiter) bus.set_compressor(SOUNDSINTH_MIDI_COMPRESSOR_THRESHOLD, 0);
}

void bus_attach_track(soundsinth::audio::MixBus& bus, soundsinth::engine::TrackerEngine& engine, const soundsinth::model::Song& song, const AppArgs& args) {
    bus.start_track();
    bus.add_source(engine.as_sound_source());
    bus.set_limiter(song.limiter_enabled && !args.no_limiter);
    bus.set_soft_clip(song.soft_clip_enabled && !args.no_limiter);
    bus_auto_volume(bus, song.limiter_enabled && !args.no_limiter);
    bus.set_highpass_hz(g_highpass_hz >= 0 ? static_cast<uint32_t>(g_highpass_hz) : soundsinth::audio::MixBus::kHighpassHz, soundsinth::engine::kSampleRateHz);
}

void bus_apply_overrides(soundsinth::audio::MixBus& bus, const AppArgs& args, bool verbose) {
    apply_soft_curve(bus, args, verbose);
    if (args.comp_threshold > 0) {
        bus.set_limiter(true);
        bus.set_compressor(args.comp_threshold, args.comp_amount);
    }
}

// Офлайн-рендер в WAV-файл, быстрее реального времени, в одном потоке.
// Куски строго по SOUNDSINTH_AUDIO_BUFFER_FRAMES, как у RenderTask на плате:
// движок и сглаживание громкости считают по батчу, другой размер куска дал
// бы другой WAV. Пул буферов здесь не нужен - он для передачи между
// задачей рендера и прерыванием вывода.
// per_block - перед каждым куском (--board-load: фоновая догрузка).
void render_to_wav(soundsinth::audio::MixBus& bus, const char* path, uint32_t total_frames, void (*per_block)(void*, uint32_t), void* per_block_user) {
    pc::WavWriter wav;
    if (!wav.open(path, kSampleRate)) {
        std::fprintf(stderr, "could not open %s for writing\n", path);
        return;
    }

    int16_t buf[SOUNDSINTH_AUDIO_BUFFER_FRAMES * 2];
    for (uint32_t produced = 0; produced < total_frames;) {
        const uint32_t left  = total_frames - produced;
        const uint32_t chunk = left < SOUNDSINTH_AUDIO_BUFFER_FRAMES ? left : SOUNDSINTH_AUDIO_BUFFER_FRAMES;
        if (per_block) per_block(per_block_user, chunk);
        bus.render(buf, chunk);
        wav.write_frames(buf, chunk);
        produced += chunk;
    }

    wav.close();
    std::printf("written %s (%u frames, %.2f s)\n", path, total_frames, static_cast<double>(total_frames) / kSampleRate);
}

// Вывод на звуковую карту: платформонезависимая
// player::audio::RenderTask заполняет пул буферов, sdl_sink его
// вычерпывает задачей в роли прерывания. Платформенное здесь только
// устройство вывода (sdl_sink) и CLI-режим.
void play_live(soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool, double seconds) {
    if (!pc::sdl_sink_start(pool)) {
        std::fprintf(stderr, "could not open the SDL2 audio device\n");
        return;
    }

    player::audio::RenderTask render_task(bus, pool);

    std::printf("playing 440 Hz through SDL2 (%.1f s)...\n", seconds);
    platform::os_task_delay_ms(static_cast<uint32_t>(seconds * 1000.0));

    // sink должен оставаться активным (продолжать вычерпывать пул), пока
    // render_task не остановится - иначе она может зависнуть в
    // begin_write() в ожидании свободного слота, который некому освобождать.
    render_task.stop();
    pc::sdl_sink_stop();
}

// Поканальный экспорт (--by-channel-dir) - сверка с OpenMPT и другими
// плеерами по каналам отдельно, см. set_solo_channel в tracker_engine.h.
// TrackerEngine пересоздаётся на каждый канал: состояние голосов и
// тиков от предыдущего прогона переиспользовать нельзя - трек
// переигрывается целиком.
void render_by_channel(const AppArgs& args, soundsinth::audio::MixBus& bus, soundsinth::memory::TrackMemory& mem, const soundsinth::model::Song& song,
                       soundsinth::engine::TrackerEngine*& engine, uint32_t total_frames) {
    static int32_t discard[SOUNDSINTH_AUDIO_BUFFER_FRAMES * 2];
    std::error_code mkdir_ec;
    std::filesystem::create_directories(args.by_channel_dir, mkdir_ec);

    std::string base   = args.wav_path;
    const size_t slash = base.find_last_of("/\\");
    if (slash != std::string::npos) base = base.substr(slash + 1);
    const size_t dot = base.find_last_of('.');
    if (dot != std::string::npos) base = base.substr(0, dot);

    for (uint8_t ch = 0; ch < song.channel_count && ch < SOUNDSINTH_MAX_CHANNELS; ++ch) {
        bus.remove_source(engine->as_sound_source());
        delete engine;
        engine = new soundsinth::engine::TrackerEngine(song, mem, g_mod_pan, g_mod_steps);
        engine->set_solo_channel(ch, discard, SOUNDSINTH_AUDIO_BUFFER_FRAMES);
        if (args.voice_cull) { // сброс голосов по модели загрузки, как на плате
            engine->set_voice_cull_enabled(true);
            engine->set_model_load_enabled(true);
        }
        bus_attach_track(bus, *engine, song, args);
        bus_apply_overrides(bus, args, false);

        char ch_path[1024];
        std::snprintf(ch_path, sizeof(ch_path), "%s/%s_ch%02u.wav", args.by_channel_dir, base.c_str(), static_cast<unsigned>(ch + 1));
        render_to_wav(bus, ch_path, total_frames);
    }
}

} // namespace pc::app
