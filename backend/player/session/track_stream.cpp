// SPDX-License-Identifier: MIT
// Треки без песни движка: журнал VGM, MP3 и модуль трекера чипа. Вид файла
// по первым байтам и загрузка в поток плеера.

#include <cinttypes>
#include <new>

#include "platform/compiler.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "core/io/byte_source.h"
#include "core/vgm/vgm_format.h"

#include "player/session/track_session.h"
#include "player/settings.h"
#include "player/state/playback.h"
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

namespace player::session {

// Байт подписи VGM и MP3 в начале файла.
constexpr uint32_t kSniffBytes = 4;
// Короче модуль чипа не бывает.
constexpr uint32_t kChiptuneMin = 16;

FileKind file_kind() {
    const soundsinth::io::ByteSource src = g_session.req->src;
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
    if (size > soundsinth::chiptune::kMaxFile || size < kChiptuneMin) return FileKind::Song;
    const uint32_t n = size < soundsinth::chiptune::kHeadBytes ? size : soundsinth::chiptune::kHeadBytes;
    if (!src.seek(src.self, 0) || src.read(src.self, head, n) != n) return FileKind::Song;
    return soundsinth::chiptune::sniff(head, n, size) ? FileKind::Chiptune : FileKind::Song;
#endif
}

namespace {

#if SOUNDSINTH_WITH_CHIPTUNE
// Длина и сведения о треке - клиенту. Журнал ещё пишется - длина неизвестна.
void publish_chiptune(const soundsinth::chiptune::Track& t) {
    Track& tr                   = g_session.track;
    tr.load_result.total_frames = soundsinth::vgm::track_frames(*t.player);
    tr.end_fade                 = soundsinth::vgm::track_fade_frames(*t.player);
    TrackMeta m;
    m.format       = load::TrackFormat::Chiptune;
    m.total_frames = tr.load_result.total_frames;
    m.file_song    = &state::g_song;
    m.vgm          = t.player;
    m.chiptune     = &t;
    publish_meta(m);
}

// Журнал модуля дописан: длина и затухание - звуку и клиенту.
SOUNDSINTH_NOINLINE void chiptune_converted() {
    Track& tr                            = g_session.track;
    const soundsinth::chiptune::Track& t = tr.conversion->track;
    tr.conversion                        = nullptr;
    publish_chiptune(t);
    state::publish_track_end(tr.load_result.total_frames, tr.end_fade);
    debug_logf("chiptune: converted by %" PRIu32 " ms of play, %" PRIu32 " frames, log %" PRIu32 " B, starved batches %" PRIu32 "\n",
               state::g_playback_frames.load(std::memory_order_relaxed) / (soundsinth::kSampleRateHz / 1000u), t.frames, t.log_bytes, t.player->starved());
}

// Модуль трекера чипа: переводится в журнал VGM в PSRAM трека и играется плеером VGM.
// AY: раскладка каналов - AY_STEREO, уровни YM2149 - у эмуляции AY с YM.
// search - модуль ищется внутри файла после отказа загрузчиков песен; не
// нашёлся - nullptr, их причины отказа остаются.
SOUNDSINTH_NOINLINE soundsinth::audio::StreamTrack* load_chiptune(bool search) {
    Track& tr = g_session.track;
    if (!search) tr.load_result = load::SessionLoadResult{};
    const uint32_t started_us = platform::mono_us();
    const PlayerSettings& s   = player::settings();
    const bool ym             = s.chiptune_ym;
    soundsinth::vgm::set_rhythm_rom(s.rhythm_rom); // YM2608 записей S98
    soundsinth::chiptune::Track t;
    const soundsinth::chiptune::SongPick pick{g_session.req->song, g_session.req->song_seconds, g_session.req->song_fade};
    if (!soundsinth::chiptune::load_track_start(g_session.req->src, state::g_track_memory, s.ay_stereo, ym, t, &tr.load_result.error, &serve_long_work, nullptr,
                                                search, pick)) {
        return nullptr;
    }
    soundsinth::audio::StreamTrack* const stream = soundsinth::vgm::stream_track(*t.player, state::g_track_memory);
    if (stream == nullptr) {
        tr.load_result.error = "no arena for the module stream";
        return nullptr;
    }
    tr.load_result        = load::SessionLoadResult{};
    tr.load_result.format = load::TrackFormat::Chiptune;
    tr.conversion         = t.conversion;
    new (&state::g_song) soundsinth::model::Song();
    publish_chiptune(t);
    publish_progress(0, 0, 0);
    char tag[2][48];
    t.player->tag(soundsinth::vgm::fmt::kGd3Title, tag[0], sizeof(tag[0]));
    t.player->tag(soundsinth::vgm::fmt::kGd3Author, tag[1], sizeof(tag[1]));
    // Две строки: с названием и автором по 47 знаков одна не влезает в буфер журнала.
    debug_logf("chiptune: %s %x.%x, %" PRIu32 " chip%s %s, file %" PRIu32 " B from %" PRIu32 ", %" PRIu32 " frames, log %" PRIu32 " B, converted in %" PRIu32
               " ms\n",
               t.format, static_cast<unsigned>(t.version >> 8), static_cast<unsigned>((t.version >> 4) & 0xfu), t.player->info().count,
               t.player->info().count == 1 ? "" : "s", soundsinth::vgm::part_name(t.player->info().chips[0]), g_session.req->length, t.at, t.frames,
               t.log_bytes, (platform::mono_us() - started_us) / 1000u);
    debug_logf("chiptune: \"%s\" by %s\n", tag[0], tag[1]);
    if (t.packer != nullptr) debug_logf("chiptune: unpacked %s\n", t.packer);
    return stream;
}
#endif

#if SOUNDSINTH_WITH_VGM
// Журнал дочитан: тег GD3 у .vgz приходит только теперь - сведения о треке
// клиенту заново; полоса полная.
SOUNDSINTH_NOINLINE void vgm_loaded() {
    Track& tr                         = g_session.track;
    const soundsinth::vgm::Loading& l = *tr.vgm_loading;
    tr.vgm_loading                    = nullptr;
    refresh_flags();
    debug_logf("vgm: loaded %" PRIu32 " of %" PRIu32 " B%s, starved batches %" PRIu32 "\n", soundsinth::vgm::loading_file_bytes(l),
               soundsinth::vgm::loading_file_size(l), soundsinth::vgm::loading_bad(l) ? ", the file is damaged" : "", tr.vgm->starved());
    TrackMeta m;
    m.format    = load::TrackFormat::Vgm;
    m.file_info = false;
    m.vgm       = tr.vgm;
    publish_meta(m);
    publish_progress(0, 0, 0);
}

SOUNDSINTH_NOINLINE void log_vgm(const soundsinth::vgm::Player& track, uint32_t file_bytes, uint32_t load_ms) {
    const soundsinth::vgm::Info& info = track.info();
    debug_logf("vgm: version %x.%02x, file %" PRIu32 " B, %" PRIu32 " s%s, chips %" PRIu32 ", chip memory %u B, arena %u B, loaded in %" PRIu32 " ms\n",
               static_cast<unsigned>(info.version >> 8), static_cast<unsigned>(info.version & 0xffu), file_bytes, info.total_samples / soundsinth::vgm::kRate,
               info.loop_start != 0 ? " with a loop" : "", info.count, static_cast<unsigned>(soundsinth::vgm::Player::memory_need(info)),
               static_cast<unsigned>(soundsinth::memory::arena_used(state::g_track_memory.resident)), load_ms);
    for (uint32_t i = 0; i < info.count; ++i) {
        debug_logf("vgm: chip %s%s at %" PRIu32 " Hz, volume %u/256, SSG %u/256\n", soundsinth::vgm::chip_name(info.chips[i].kind),
                   info.chips[i].second ? " (second)" : "", info.chips[i].clock, static_cast<unsigned>(info.chips[i].volume),
                   static_cast<unsigned>(info.chips[i].ssg_volume));
    }
    if (info.unsupported != nullptr) debug_logf("vgm: %s is in the file and stays silent\n", info.unsupported);
    for (uint32_t i = 0; i < info.count; ++i) {
        if (info.chips[i].kind != soundsinth::vgm::Chip::Ym2608) continue;
        debug_logf("vgm: YM2608 rhythm ROM %s\n",
                   player::settings().rhythm_rom != nullptr ? "from the flash" : "not flashed (configurator, ROM IMAGES) - the rhythm is silent");
        break;
    }
    // Теги: трек, игра, система. Строка журнала - до 192 байт.
    char tag[3][48];
    using namespace soundsinth::vgm::fmt;
    const bool named =
        track.tag(kGd3Title, tag[0], sizeof(tag[0])) | track.tag(kGd3Game, tag[1], sizeof(tag[1])) | track.tag(kGd3System, tag[2], sizeof(tag[2]));
    if (named) debug_logf("vgm: \"%s\" - %s (%s)\n", tag[0], tag[1], tag[2]);
}

// Журнал VGM вместо песни: файл целиком в PSRAM трека, плеер и чипы в арене.
// Сэмплов и плана догрузки нет. nullptr - отказ, причина в load_result.
SOUNDSINTH_NOINLINE soundsinth::audio::StreamTrack* load_vgm() {
    Track& tr                         = g_session.track;
    tr.load_result                    = load::SessionLoadResult{};
    const uint32_t started_us         = platform::mono_us();
    soundsinth::vgm::Loading* loading = nullptr;
    soundsinth::vgm::set_rhythm_rom(player::settings().rhythm_rom);
    soundsinth::vgm::Player* const track =
        soundsinth::vgm::load_track_loading(g_session.req->src, state::g_track_memory, &loading, &tr.load_result.error, &serve_long_work, nullptr);
    if (track == nullptr) return nullptr;
    soundsinth::audio::StreamTrack* const stream = soundsinth::vgm::stream_track(*track, state::g_track_memory);
    if (stream == nullptr) {
        tr.load_result.error = "no arena for the VGM stream";
        return nullptr;
    }
    tr.load_result.format       = load::TrackFormat::Vgm;
    tr.vgm_loading              = loading;
    tr.vgm                      = track;
    tr.load_result.total_frames = soundsinth::vgm::track_frames(*track);
    tr.end_fade                 = soundsinth::vgm::track_fade_frames(*track);
    // Счётчики песни клиенту - нули: паттернов и сэмплов у журнала нет.
    new (&state::g_song) soundsinth::model::Song();
    TrackMeta m;
    m.format       = load::TrackFormat::Vgm;
    m.total_frames = tr.load_result.total_frames;
    m.file_song    = &state::g_song;
    m.vgm          = track;
    publish_meta(m);
    publish_progress(0, 0, 0);
    log_vgm(*track, g_session.req->length, (platform::mono_us() - started_us) / 1000u);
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
               soundsinth::mp3::Stream::work_bytes(), static_cast<unsigned>(soundsinth::memory::arena_used(state::g_track_memory.resident)));
    if (t.tags[0][0] != '\0' || t.tags[1][0] != '\0') debug_logf("mp3: \"%s\" - %s (%s)\n", t.tags[0], t.tags[1], t.tags[2]);
}

// MP3 вместо песни: кольцо файла в PSRAM трека, поток и декодер в арене, а
// кольцо дальше пополняет фоновый шаг. Кадра конца нет - трек кончается с
// файлом; длина уходит клиенту только для показа. nullptr - отказ, причина в
// load_result.
SOUNDSINTH_NOINLINE soundsinth::audio::StreamTrack* load_mp3() {
    Track& tr                       = g_session.track;
    tr.load_result                  = load::SessionLoadResult{};
    const uint32_t started_us       = platform::mono_us();
    soundsinth::mp3::Track* const t = soundsinth::mp3::load_track(g_session.req->src, state::g_track_memory, &tr.load_result.error);
    if (t == nullptr) return nullptr;
    tr.mp3                = t;
    tr.load_result.format = load::TrackFormat::Mp3;
    new (&state::g_song) soundsinth::model::Song();
    TrackMeta m;
    m.format       = load::TrackFormat::Mp3;
    m.total_frames = t->total_frames;
    m.file_song    = &state::g_song;
    m.mp3          = t;
    publish_meta(m);
    publish_progress(0, 0, 0);
    log_mp3(*t, g_session.req->length, (platform::mono_us() - started_us) / 1000u);
    return &t->iface;
}
#endif

} // namespace

soundsinth::audio::StreamTrack* load_stream(FileKind kind) {
    switch (kind) {
#if SOUNDSINTH_WITH_VGM
        case FileKind::Vgm:
            return load_vgm();
#endif
#if SOUNDSINTH_WITH_MP3
        case FileKind::Mp3:
            return load_mp3();
#endif
#if SOUNDSINTH_WITH_CHIPTUNE
        case FileKind::Chiptune:
            return load_chiptune(/*search=*/false);
#endif
        default:
            return nullptr;
    }
}

soundsinth::audio::StreamTrack* load_embedded_chiptune() {
#if SOUNDSINTH_WITH_CHIPTUNE
    if (g_session.req->length <= soundsinth::chiptune::kSearchMax) return load_chiptune(true);
#endif
    return nullptr;
}

bool stream_feed() {
#if SOUNDSINTH_WITH_VGM
    if (g_session.track.vgm_loading != nullptr) {
        if (soundsinth::vgm::loading_step(*g_session.track.vgm_loading, g_session.req->src)) return true;
        vgm_loaded();
        return false;
    }
#endif
#if SOUNDSINTH_WITH_CHIPTUNE
    if (g_session.track.conversion != nullptr) {
        // Отдых длиной в шаг: без него запись журнала занимает общую память, и
        // рендер плотного места опаздывает.
        Track& tr          = g_session.track;
        const uint32_t now = platform::mono_us();
        if (now - tr.convert_ended_us < tr.convert_rest_us) return false;
        const bool more     = soundsinth::chiptune::convert_step(*tr.conversion);
        tr.convert_ended_us = platform::mono_us();
        tr.convert_rest_us  = tr.convert_ended_us - now;
        if (more) return true;
        chiptune_converted();
        return false;
    }
#endif
#if SOUNDSINTH_WITH_MP3
    return soundsinth::mp3::feed_paced(*g_session.track.mp3, g_session.req->src, platform::mono_us());
#else
    return false;
#endif
}

} // namespace player::session

namespace player {

// Не встраивается: зовётся из позиции клиента, а та - из его ожиданий в SRAM.
SOUNDSINTH_NOINLINE bool track_stream_progress([[maybe_unused]] uint16_t& all, [[maybe_unused]] uint16_t& left, [[maybe_unused]] uint16_t& done) {
    const session::Track& tr = session::g_session.track;
    if (!tr.needs_feed() || tr.conversion != nullptr) return false;
#if SOUNDSINTH_WITH_VGM
    // VGM: полоса - прочитанное из файла в КБ.
    if (tr.vgm_loading != nullptr) {
        const uint32_t a = (soundsinth::vgm::loading_file_size(*tr.vgm_loading) + 1023u) / 1024u;
        const uint32_t g = soundsinth::vgm::loading_file_bytes(*tr.vgm_loading) / 1024u;
        all              = static_cast<uint16_t>(a);
        left             = static_cast<uint16_t>(a - g);
        done             = static_cast<uint16_t>(g);
        return true;
    }
#endif
#if SOUNDSINTH_WITH_MP3
    constexpr uint16_t kAll          = soundsinth::mp3::kRingBytes / 1024u;
    const soundsinth::mp3::Stream& s = tr.mp3->stream;
    // Файл дочитан - полоса полная.
    const uint16_t got = s.feed_done() ? kAll : static_cast<uint16_t>(s.buffered() / 1024u);
    all                = kAll;
    left               = static_cast<uint16_t>(kAll - got);
    done               = got;
    return true;
#else
    return false;
#endif
}

} // namespace player
