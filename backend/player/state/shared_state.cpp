// SPDX-License-Identifier: MIT
#include "player/state/playback.h"
#include "player/state/telemetry.h"
#include "player/state/track.h"

namespace player::state {

soundsinth::memory::TrackMemory g_track_memory;
soundsinth::midi::bank::Bank g_bank;
soundsinth::midi::bank::Bank g_flash_bank;
std::atomic<bool> g_banks_ready{false};
soundsinth::model::Song g_song;
std::atomic<uint32_t> g_song_generation{0};
std::atomic<uint32_t> g_stale_generation{0};
std::atomic<uint32_t> g_app_task_loops{0};
std::atomic<uint32_t> g_engine_generation{0};
std::atomic<uint32_t> g_track_end_frame{0};
std::atomic<soundsinth::audio::StreamTrack*> g_stream{nullptr};
std::atomic<uint32_t> g_track_end_fade{0};
std::atomic<bool> g_meter_wanted{false};
std::atomic<uint32_t> g_vu{0};
std::atomic<uint32_t> g_spectrum[kSpectrumWords];
std::atomic<uint32_t> g_meter_seq{0};
std::atomic<uint32_t> g_playback_frames{0};
std::atomic<bool> g_teardown_requested{false};
std::atomic<bool> g_song_ended{false};
std::atomic<bool> g_playback_finished{false};
std::atomic<bool> g_playback_paused{false};
std::atomic<uint8_t> g_user_volume{0};
std::atomic<uint16_t> g_start_order{0};
std::atomic<bool> g_auto_volume_on{false};
std::atomic<bool> g_stream_starved{false};
std::atomic<bool> g_nmi_mute{false};
std::atomic<uint32_t> g_seek_frames{0};
std::atomic<uint16_t> g_order_pos{0};
std::atomic<uint16_t> g_row_pos{0};
std::atomic<uint8_t> g_channel_note[kTelemetryChannels]{};
std::atomic<uint8_t> g_channel_volume[kTelemetryChannels]{};
std::atomic<uint8_t> g_speed{0};
std::atomic<bool> g_engine_alive{false};
std::atomic<bool> g_load_in_progress{false};
std::atomic<bool> g_background_loading{false};
std::atomic<uint32_t> g_render_busy_us{0};
std::atomic<uint32_t> g_voice_count_ticks{0};
std::atomic<uint32_t> g_voice_count_sq_sum{0};
std::atomic<uint32_t> g_voice_count_peak{0};
std::atomic<uint32_t> g_voice_cull_level{0};
std::atomic<uint32_t> g_samples_in_use[kSamplesInUseWords];

bool try_stop_engine_for_load() {
    g_load_in_progress.store(true, std::memory_order_seq_cst);
    if (!g_engine_alive.load(std::memory_order_seq_cst)) return true;
    g_teardown_requested.store(true, std::memory_order_release);
    return false;
}

bool try_mark_engine_alive() {
    g_engine_alive.store(true, std::memory_order_seq_cst);
    if (!g_load_in_progress.load(std::memory_order_seq_cst)) return true;
    g_engine_alive.store(false, std::memory_order_release);
    return false;
}

void track_load_begin(util::ServiceFn service, void* user) {
    while (!try_stop_engine_for_load()) {
        if (service) service(user);
    }
    // Движок снят и не соберётся, пока загрузка идёт. Просьба о сносе,
    // поставленная в цикле после того, как Core0 уже снял движок, живому
    // движку не нужна, а остаться не должна: Core0 снёс бы ею следующий,
    // только что собранный.
    g_teardown_requested.store(false, std::memory_order_release);
    // Песня текущего поколения переписывается. Видна app_task после
    // release-записи track_load_end.
    g_stale_generation.store(g_song_generation.load(std::memory_order_relaxed), std::memory_order_relaxed);
    // Позиция и карта прошлого трека. Писатель снят, новый движок опубликует
    // свои с первого тика; до него вытеснение видит позицию 0 - "ещё ничего
    // не отыграло", а не позицию прошлого трека.
    for (auto& w : g_samples_in_use) {
        w.store(0, std::memory_order_relaxed);
    }
    g_order_pos.store(0, std::memory_order_relaxed);
    g_row_pos.store(0, std::memory_order_relaxed);
    for (uint8_t c = 0; c < kTelemetryChannels; ++c) {
        g_channel_note[c].store(0, std::memory_order_relaxed);
        g_channel_volume[c].store(0, std::memory_order_relaxed);
    }
    g_speed.store(0, std::memory_order_relaxed);
    // Конец прошлого трека. Здесь, а не в начале сессии: старый движок уже
    // снят и не допишет g_song_ended поверх сброса, и сброс получает и
    // модуль плеера GS - иначе после доигравшего трека платы он играл бы в
    // тишину.
    reset_transport();
}

void reset_transport() {
    g_song_ended.store(false, std::memory_order_relaxed);
    g_playback_finished.store(false, std::memory_order_relaxed);
    g_playback_paused.store(false, std::memory_order_relaxed);
    g_seek_frames.store(0, std::memory_order_relaxed);
}

void track_load_end() {
    g_load_in_progress.store(false, std::memory_order_release);
}

namespace {

void put_loaded_track(uint32_t end_frame, soundsinth::audio::StreamTrack* stream, uint32_t end_fade) {
    g_playback_frames.store(0, std::memory_order_relaxed);
    g_track_end_frame.store(end_frame, std::memory_order_relaxed);
    g_track_end_fade.store(end_fade, std::memory_order_relaxed);
    g_stream.store(stream, std::memory_order_relaxed);
    g_start_order.store(0, std::memory_order_relaxed);
}

} // namespace

void stage_loaded_track() {
    put_loaded_track(0, nullptr, 0);
}

void publish_loaded_track(uint32_t end_frame, soundsinth::audio::StreamTrack* stream, uint32_t end_fade) {
    put_loaded_track(end_frame, stream, end_fade);
    g_song_generation.fetch_add(1, std::memory_order_release);
}

} // namespace player::state
