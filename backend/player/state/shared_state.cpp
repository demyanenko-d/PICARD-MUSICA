// SPDX-License-Identifier: MIT
#include "player/state/playback.h"
#include "player/state/telemetry.h"
#include "player/state/track.h"

#include "player/settings.h"

namespace player {

Telemetry detail::g_telemetry;
PlaybackStatus detail::g_playback_status;
soundsinth::memory::TrackMemory detail::g_track_memory;
soundsinth::model::Song detail::g_song;
PlayerSettings detail::g_settings;

BankPresence bank_presence() {
    if (!state::g_banks_ready.load(std::memory_order_acquire)) return {};
    return {true, state::g_bank.valid(), state::g_flash_bank.valid()};
}

void restart_endless(uint16_t order) {
    state::restart_song_endless(order);
}

void forget_built_track() {
    state::forget_built_track();
}

void set_bank_service(util::ServiceFn fn) {
    state::g_bank.serve       = fn;
    state::g_flash_bank.serve = fn;
}

void image_hold(util::ServiceFn wait, void* user) {
    state::track_load_begin(wait, user);
}

bool image_hold_try() {
    return state::try_stop_engine_for_load();
}

void image_release() {
    state::track_load_end();
}

void image_stage() {
    state::stage_loaded_track();
}

} // namespace player

namespace player::state {

soundsinth::midi::bank::Bank g_bank;
soundsinth::midi::bank::Bank g_flash_bank;
std::atomic<bool> g_banks_ready{false};
std::atomic<uint32_t> g_stale_generation{0};
std::atomic<uint32_t> g_track_end_frame{0};
std::atomic<soundsinth::audio::StreamTrack*> g_stream{nullptr};
std::atomic<uint32_t> g_track_end_fade{0};
std::atomic<bool> g_teardown_requested{false};
std::atomic<uint16_t> g_start_order{0};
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
    g_playback_frames.store(0, std::memory_order_relaxed);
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

void publish_track_end(uint32_t end_frame, uint32_t end_fade) {
    g_track_end_fade.store(end_fade, std::memory_order_relaxed);
    g_track_end_frame.store(end_frame, std::memory_order_release);
}

void publish_loaded_track(uint32_t end_frame, soundsinth::audio::StreamTrack* stream, uint32_t end_fade) {
    put_loaded_track(end_frame, stream, end_fade);
    g_song_generation.fetch_add(1, std::memory_order_release);
}

} // namespace player::state
