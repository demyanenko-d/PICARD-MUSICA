// SPDX-License-Identifier: MIT
#include "machine/session/stream_load.h"

#include <cinttypes>
#include <new>

#include "platform/compiler.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "core/io/byte_source.h"
#include "core/vgm/vgm_format.h"

#include "player/config/config_service.h"
#include "player/config/rom_areas.h"
#include "player/state/track.h"
#if SOUNDSINTH_WITH_CHIPTUNE
#include "core/chiptune/chiptune_track.h"
#endif
#if SOUNDSINTH_WITH_MP3
#include "core/mp3/mp3_track.h"
#endif
#if SOUNDSINTH_WITH_VGM
#include "core/vgm/vgm_track.h"
#endif

#include "machine/protocol/track_meta.h"
#include "machine/session/session.h"

namespace machine {

// Байт подписи VGM и MP3 в начале файла.
constexpr uint32_t kSniffBytes = 4;

// Модулю нужны начало файла и хвост файла с меткой 02TS.
FileKind session_file_kind(SessionOrchestrator& orch) {
    const soundsinth::io::ByteSource src = orch.current_bus_source->as_byte_source();
#if SOUNDSINTH_WITH_CHIPTUNE
    uint8_t head[soundsinth::chiptune::kHeadBytes] = {};
#else
    uint8_t head[kSniffBytes] = {};
#endif
    if (!src.seek(src.self, 0) || src.read(src.self, head, kSniffBytes) != kSniffBytes) return FileKind::Song;
#if SOUNDSINTH_WITH_VGM
    if (soundsinth::vgm::sniff(head, kSniffBytes)) return FileKind::Vgm;
#endif
#if SOUNDSINTH_WITH_MP3
    if (soundsinth::mp3::sniff(head, kSniffBytes)) return FileKind::Mp3;
#endif
#if !SOUNDSINTH_WITH_CHIPTUNE
    return FileKind::Song;
#else
    const uint32_t size = src.size(src.self);
    if (size > soundsinth::chiptune::kMaxFile || size < soundsinth::chiptune::kTailBytes) return FileKind::Song;
    const uint32_t n                               = size < soundsinth::chiptune::kHeadBytes ? size : soundsinth::chiptune::kHeadBytes;
    uint8_t tail[soundsinth::chiptune::kTailBytes] = {};
    if (!src.seek(src.self, 0) || src.read(src.self, head, n) != n) return FileKind::Song;
    // Хвост нужен только подвалу 02TS: у файла длиннее kTsFileMax его нет,
    // чтение хвоста стоило бы хосту лишнего окна и перемотки.
    if (size <= soundsinth::chiptune::kTsFileMax && (!src.seek(src.self, size - soundsinth::chiptune::kTailBytes) ||
                                                     src.read(src.self, tail, soundsinth::chiptune::kTailBytes) != soundsinth::chiptune::kTailBytes)) {
        return FileKind::Song;
    }
    return soundsinth::chiptune::sniff(head, n, tail, size) ? FileKind::Chiptune : FileKind::Song;
#endif
}

namespace {

#if SOUNDSINTH_WITH_CHIPTUNE
// Модуль трекера чипа: переводится в журнал VGM в PSRAM трека и играется плеером VGM.
// AY: раскладка каналов - AY_STEREO, уровни YM2149 - у эмуляции AY с YM.
// search - модуль ищется внутри файла после отказа загрузчиков песен; не
// нашёлся - nullptr, их причины отказа остаются.
SOUNDSINTH_NOINLINE soundsinth::audio::StreamTrack* load_chiptune(SessionOrchestrator& orch, bool search) {
    if (!search) orch.track.load_result = player::load::SessionLoadResult{};
    const uint32_t started_us = platform::mono_us();
    const auto& s             = player::config::settings();
    const bool ym             = s.ay_emulation >= static_cast<uint8_t>(player::config::AyEmulation::Ym2149);
    soundsinth::chiptune::Track t;
    if (!soundsinth::chiptune::load_track(orch.current_bus_source->as_byte_source(), player::state::g_track_memory, s.ay_stereo, ym, t,
                                          &orch.track.load_result.error, &serve_without_wait, nullptr, search)) {
        return nullptr;
    }
    soundsinth::audio::StreamTrack* const stream = soundsinth::vgm::stream_track(*t.player, player::state::g_track_memory);
    if (stream == nullptr) {
        orch.track.load_result.error = "no arena for the module stream";
        return nullptr;
    }
    orch.track.load_result              = player::load::SessionLoadResult{};
    orch.track.load_result.format       = player::load::TrackFormat::Chiptune;
    orch.track.load_result.total_frames = soundsinth::vgm::track_frames(*t.player);
    orch.track.end_fade                 = soundsinth::vgm::track_fade_frames(*t.player);
    new (&player::state::g_song) soundsinth::model::Song();
    protocol::publish_file_info(orch.track.load_result.total_frames, player::state::g_song);
    protocol::publish_track_meta(orch.protocol, player::load::TrackFormat::Chiptune, nullptr, t.player, nullptr, &t);
    orch.protocol.set_psram_stats(0, 0, 0);
    char tag[2][48];
    t.player->tag(soundsinth::vgm::fmt::kGd3Title, tag[0], sizeof(tag[0]));
    t.player->tag(soundsinth::vgm::fmt::kGd3Author, tag[1], sizeof(tag[1]));
    // Две строки: с названием и автором по 47 знаков одна не влезает в буфер журнала.
    debug_logf("chiptune: %s %x.%x, %" PRIu32 " chip%s %s, file %" PRIu32 " B from %" PRIu32 ", %" PRIu32 " frames, log %" PRIu32 " B, converted in %" PRIu32
               " ms\n",
               t.format, static_cast<unsigned>(t.version >> 8), static_cast<unsigned>((t.version >> 4) & 0xfu), t.player->info().count,
               t.player->info().count == 1 ? "" : "s", soundsinth::vgm::part_name(t.player->info().chips[0]), orch.pending_file_length, t.at, t.frames,
               t.log_bytes, (platform::mono_us() - started_us) / 1000u);
    debug_logf("chiptune: \"%s\" by %s\n", tag[0], tag[1]);
    if (t.packer != nullptr) debug_logf("chiptune: unpacked %s\n", t.packer);
    return stream;
}
#endif

#if SOUNDSINTH_WITH_VGM

// Журнал дочитан: тег GD3 у .vgz приходит только теперь - метаданные
// хосту заново; полоса полная.
SOUNDSINTH_NOINLINE void vgm_loaded(SessionOrchestrator& orch) {
    const soundsinth::vgm::Loading& l = *orch.track.vgm_loading;
    orch.track.vgm_loading            = nullptr;
    debug_logf("vgm: loaded %" PRIu32 " of %" PRIu32 " B%s, starved batches %" PRIu32 "\n", soundsinth::vgm::loading_file_bytes(l),
               soundsinth::vgm::loading_file_size(l), soundsinth::vgm::loading_bad(l) ? ", the file is damaged" : "", orch.track.vgm->starved());
    protocol::publish_track_meta(orch.protocol, player::load::TrackFormat::Vgm, nullptr, orch.track.vgm);
    orch.protocol.set_psram_stats(0, 0, 0);
}

SOUNDSINTH_NOINLINE void log_vgm(const soundsinth::vgm::Player& track, uint32_t file_bytes, uint32_t load_ms) {
    const soundsinth::vgm::Info& info = track.info();
    debug_logf("vgm: version %x.%02x, file %" PRIu32 " B, %" PRIu32 " s%s, chips %" PRIu32 ", chip memory %u B, arena %u B, loaded in %" PRIu32 " ms\n",
               static_cast<unsigned>(info.version >> 8), static_cast<unsigned>(info.version & 0xffu), file_bytes, info.total_samples / soundsinth::vgm::kRate,
               info.loop_start != 0 ? " with a loop" : "", info.count, static_cast<unsigned>(soundsinth::vgm::Player::memory_need(info)),
               static_cast<unsigned>(soundsinth::memory::arena_used(player::state::g_track_memory.resident)), load_ms);
    for (uint32_t i = 0; i < info.count; ++i) {
        debug_logf("vgm: chip %s%s at %" PRIu32 " Hz, volume %u/256, SSG %u/256\n", soundsinth::vgm::chip_name(info.chips[i].kind),
                   info.chips[i].second ? " (second)" : "", info.chips[i].clock, static_cast<unsigned>(info.chips[i].volume),
                   static_cast<unsigned>(info.chips[i].ssg_volume));
    }
    if (info.unsupported != nullptr) debug_logf("vgm: %s is in the file and stays silent\n", info.unsupported);
    for (uint32_t i = 0; i < info.count; ++i) {
        if (info.chips[i].kind != soundsinth::vgm::Chip::Ym2608) continue;
        debug_logf("vgm: YM2608 rhythm ROM %s\n", player::config::rom_image(platform::RomArea::Rhythm) != nullptr
                                                      ? "from the flash"
                                                      : "not flashed (configurator, ROM IMAGES) - the rhythm is silent");
        break;
    }
    // Теги: трек, игра, система. Строка журнала - до 192 байт.
    char tag[3][48];
    using namespace soundsinth::vgm::fmt;
    const bool named =
        track.tag(kGd3Title, tag[0], sizeof(tag[0])) | track.tag(kGd3Game, tag[1], sizeof(tag[1])) | track.tag(kGd3System, tag[2], sizeof(tag[2]));
    if (named) debug_logf("vgm: \"%s\" - %s (%s)\n", tag[0], tag[1], tag[2]);
}

// Ударные YM2608 - образ ПЗУ чипа, 8 КБ, прошитый пользователем в область
// флеша (конфигуратор, ROM IMAGES). В прошивке его нет: это код Yamaha.
static_assert(platform::rom_area_bytes(platform::RomArea::Rhythm) == soundsinth::vgm::kRhythmRomBytes, "the rhythm ROM area is the chip ROM");

// Журнал VGM вместо песни: файл целиком в PSRAM трека, плеер и чипы в арене.
// Сэмплов и плана догрузки нет. nullptr - отказ, причина в load_result.
SOUNDSINTH_NOINLINE soundsinth::audio::StreamTrack* load_vgm(SessionOrchestrator& orch) {
    orch.track.load_result            = player::load::SessionLoadResult{};
    const uint32_t started_us         = platform::mono_us();
    soundsinth::vgm::Loading* loading = nullptr;
    soundsinth::vgm::set_rhythm_rom(player::config::rom_image(platform::RomArea::Rhythm));
    soundsinth::vgm::Player* const track = soundsinth::vgm::load_track_loading(orch.current_bus_source->as_byte_source(), player::state::g_track_memory,
                                                                               &loading, &orch.track.load_result.error, &serve_without_wait, nullptr);
    if (track == nullptr) return nullptr;
    soundsinth::audio::StreamTrack* const stream = soundsinth::vgm::stream_track(*track, player::state::g_track_memory);
    if (stream == nullptr) {
        orch.track.load_result.error = "no arena for the VGM stream";
        return nullptr;
    }
    orch.track.load_result.format       = player::load::TrackFormat::Vgm;
    orch.track.vgm_loading              = loading;
    orch.track.vgm                      = track;
    orch.track.load_result.total_frames = soundsinth::vgm::track_frames(*track);
    orch.track.end_fade                 = soundsinth::vgm::track_fade_frames(*track);
    // Счётчики песни хосту - нули: паттернов и сэмплов у журнала нет.
    new (&player::state::g_song) soundsinth::model::Song();
    protocol::publish_file_info(orch.track.load_result.total_frames, player::state::g_song);
    protocol::publish_track_meta(orch.protocol, player::load::TrackFormat::Vgm, nullptr, track);
    orch.protocol.set_psram_stats(0, 0, 0);
    log_vgm(*track, orch.pending_file_length, (platform::mono_us() - started_us) / 1000u);
    return stream;
}
#endif

#if SOUNDSINTH_WITH_MP3
SOUNDSINTH_NOINLINE void log_mp3(const soundsinth::mp3::Track& t, uint32_t file_bytes, uint32_t load_ms) {
    const soundsinth::mp3::Header& h = t.first;
    debug_logf("mp3: MPEG-%s Layer III, %" PRIu32 " Hz, %" PRIu32 " kbps, %s, file %" PRIu32 " B, ID3 %" PRIu32 " B, %" PRIu32 " s\n",
               h.mpeg1         ? "1"
               : h.hz >= 16000 ? "2"
                               : "2.5",
               h.hz, h.kbps, h.channels == 1 ? "mono" : "stereo", file_bytes, t.audio_start, t.total_frames / soundsinth::mp3::kRate);
    debug_logf("mp3: ring %" PRIu32 " KB, prefilled %" PRIu32 " B in %" PRIu32 " ms, above %" PRIu32 " KB a feed every %" PRIu32 " ms, decoder %" PRIu32
               " B, arena %u B\n",
               soundsinth::mp3::kRingBytes / 1024u, t.stream.buffered(), load_ms, soundsinth::mp3::kPaceBytes / 1024u, t.feed_us / 1000u,
               soundsinth::mp3::Stream::work_bytes(), static_cast<unsigned>(soundsinth::memory::arena_used(player::state::g_track_memory.resident)));
    if (t.tags[0][0] != '\0' || t.tags[1][0] != '\0') debug_logf("mp3: \"%s\" - %s (%s)\n", t.tags[0], t.tags[1], t.tags[2]);
}

// MP3 вместо песни: кольцо файла в PSRAM трека, поток и декодер в арене, а
// кольцо дальше пополняет цикл. Кадра конца нет - трек кончается с файлом;
// длина уходит хосту только для показа. nullptr - отказ, причина в
// load_result.
SOUNDSINTH_NOINLINE soundsinth::audio::StreamTrack* load_mp3(SessionOrchestrator& orch) {
    orch.track.load_result    = player::load::SessionLoadResult{};
    const uint32_t started_us = platform::mono_us();
    soundsinth::mp3::Track* const t =
        soundsinth::mp3::load_track(orch.current_bus_source->as_byte_source(), player::state::g_track_memory, &orch.track.load_result.error);
    if (t == nullptr) return nullptr;
    orch.track.mp3                = t;
    orch.track.load_result.format = player::load::TrackFormat::Mp3;
    new (&player::state::g_song) soundsinth::model::Song();
    protocol::publish_file_info(t->total_frames, player::state::g_song);
    protocol::publish_track_meta(orch.protocol, player::load::TrackFormat::Mp3, nullptr, nullptr, t);
    orch.protocol.set_psram_stats(0, 0, 0);
    log_mp3(*t, orch.pending_file_length, (platform::mono_us() - started_us) / 1000u);
    return &t->iface;
}
#endif

} // namespace

soundsinth::audio::StreamTrack* load_stream([[maybe_unused]] SessionOrchestrator& orch, FileKind kind) {
    switch (kind) {
#if SOUNDSINTH_WITH_VGM
        case FileKind::Vgm:
            return load_vgm(orch);
#endif
#if SOUNDSINTH_WITH_MP3
        case FileKind::Mp3:
            return load_mp3(orch);
#endif
#if SOUNDSINTH_WITH_CHIPTUNE
        case FileKind::Chiptune:
            return load_chiptune(orch, /*search=*/false);
#endif
        default:
            return nullptr;
    }
}

soundsinth::audio::StreamTrack* load_embedded_chiptune([[maybe_unused]] SessionOrchestrator& orch) {
#if SOUNDSINTH_WITH_CHIPTUNE
    if (orch.pending_file_length <= soundsinth::chiptune::kSearchMax) return load_chiptune(orch, true);
#endif
    return nullptr;
}

bool stream_feed([[maybe_unused]] SessionOrchestrator& orch) {
#if SOUNDSINTH_WITH_VGM
    if (orch.track.vgm_loading != nullptr) {
        if (soundsinth::vgm::loading_step(*orch.track.vgm_loading, orch.current_bus_source->as_byte_source())) return true;
        vgm_loaded(orch);
        return false;
    }
#endif
#if SOUNDSINTH_WITH_MP3
    return soundsinth::mp3::feed_paced(*orch.track.mp3, orch.current_bus_source->as_byte_source(), platform::mono_us());
#else
    return false;
#endif
}

// Не встраивается: send_position_if_due встроена в serve_and_wait в SRAM.
SOUNDSINTH_NOINLINE void publish_stream_buffer([[maybe_unused]] SessionOrchestrator& orch) {
#if SOUNDSINTH_WITH_VGM
    // VGM: полоса - прочитанное из файла в КБ.
    if (orch.track.vgm_loading != nullptr) {
        const uint32_t all = (soundsinth::vgm::loading_file_size(*orch.track.vgm_loading) + 1023u) / 1024u;
        const uint32_t got = soundsinth::vgm::loading_file_bytes(*orch.track.vgm_loading) / 1024u;
        orch.protocol.set_psram_stats(static_cast<uint16_t>(all), static_cast<uint16_t>(all - got), static_cast<uint16_t>(got));
        return;
    }
#endif
#if SOUNDSINTH_WITH_MP3
    constexpr uint16_t kAll          = soundsinth::mp3::kRingBytes / 1024u;
    const soundsinth::mp3::Stream& s = orch.track.mp3->stream;
    // Файл дочитан - полоса полная.
    const uint16_t got = s.feed_done() ? kAll : static_cast<uint16_t>(s.buffered() / 1024u);
    orch.protocol.set_psram_stats(kAll, static_cast<uint16_t>(kAll - got), got);
#endif
}

} // namespace machine
