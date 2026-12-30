// SPDX-License-Identifier: MIT
// Форматы мимо трекерного движка: VGM, чиптюн, MP3.

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>

#include "core/chiptune/chiptune_track.h"
#include "core/io/memory_byte_source.h"
#include "core/sequencer/tracker_engine.h"
#include "core/mp3/mp3_track.h"
#include "core/vgm/vgm_track.h"
#include "player/audio/render_task.h"

#include "app.h"

namespace pc::app {

// Модуль чипа: приёмы эмулятора; к концу игры - что увидел бы хост.
static const std::atomic<uint32_t>* g_tricks = nullptr;
static void print_shown(const soundsinth::vgm::Player& vgm) {
    if (g_tricks == nullptr) return;
    std::printf("chiptune: shown");
    for (uint32_t i = 0; i < vgm.info().count; i++) {
        if (vgm.shown(i) && !vgm.info().chips[i].second) std::printf(" %s", soundsinth::vgm::chip_name(vgm.info().chips[i].kind));
    }
    const uint32_t tricks = g_tricks->load();
    std::printf("%s%s%s%s\n", (tricks & soundsinth::chiptune::kTrickSid) != 0 ? " ESID" : "", (tricks & soundsinth::chiptune::kTrickDigi) != 0 ? " DIGI" : "",
                (tricks & soundsinth::chiptune::kTrickBuzzer) != 0 ? " SYNCBUZZER" : "", (tricks & soundsinth::chiptune::kTrickSpeaker) != 0 ? " SPEAKER" : "");
    if ((tricks & soundsinth::chiptune::kTrickRecalc) != 0) std::printf("chiptune: frequency recalculated (RECALC)%c", 10);
}

static void play_vgm_player(const AppArgs* args, soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool, soundsinth::vgm::Player& vgm,
                            uint32_t file_bytes);

// --vgm-loading: загрузка по ходу игры, перед каждым куском рендера.
static soundsinth::vgm::Loading* g_loading = nullptr;
static soundsinth::io::ByteSource g_loading_src{};
static int32_t g_loading_bps     = 0;
static uint64_t g_loading_budget = 0;

// --vgm-loading у модуля: журнал дописывается по ходу игры, шаг перед куском рендера.
static soundsinth::chiptune::Conversion* g_conversion = nullptr;

static void loading_before_render(uint32_t n) {
    if (g_conversion != nullptr && !soundsinth::chiptune::convert_step(*g_conversion)) {
        std::printf("chiptune: converted during play, %u frames, log %u B\n", static_cast<unsigned>(g_conversion->track.frames),
                    static_cast<unsigned>(g_conversion->track.log_bytes));
        g_conversion = nullptr;
    }
    if (g_loading == nullptr) return;
    if (g_loading_bps == 0) {
        while (soundsinth::vgm::loading_step(*g_loading, g_loading_src)) {
        }
        return;
    }
    g_loading_budget += static_cast<uint64_t>(g_loading_bps) * n;
    while (g_loading_budget >= static_cast<uint64_t>(soundsinth::vgm::kLoadingStepBytes) * kSampleRate) {
        g_loading_budget -= static_cast<uint64_t>(soundsinth::vgm::kLoadingStepBytes) * kSampleRate;
        if (!soundsinth::vgm::loading_step(*g_loading, g_loading_src)) break;
    }
}

// Образ ударных YM2608 из --ym2608-rom: журналам VGM и записям S98.
static void load_rhythm(const AppArgs* args) {
    static std::vector<uint8_t> rhythm;
    if (args->rhythm_rom_path == nullptr) return;
    std::ifstream rom(args->rhythm_rom_path, std::ios::binary);
    rhythm.assign((std::istreambuf_iterator<char>(rom)), std::istreambuf_iterator<char>());
    if (rhythm.size() != soundsinth::vgm::kRhythmRomBytes) {
        std::fprintf(stderr, "%s: the YM2608 rhythm ROM is %u bytes\n", args->rhythm_rom_path, static_cast<unsigned>(soundsinth::vgm::kRhythmRomBytes));
        std::exit(1);
    }
    soundsinth::vgm::set_rhythm_rom(rhythm.data());
}

// Журнал записей в чипы (VGM или VGZ) вместо песни, загрузчиком платы: файл
// в PSRAM трека, плеер в арене.
void play_vgm(const AppArgs* args, soundsinth::memory::TrackMemory& mem, soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool) {
    load_rhythm(args);
    std::ifstream in(args->play_file_path, std::ios::binary);
    static std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    static soundsinth::io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
    const char* error                    = nullptr;
    soundsinth::vgm::Player* const track = args->vgm_loading_bps < 0 ? soundsinth::vgm::load_track(src.as_byte_source(), mem, &error)
                                                                     : soundsinth::vgm::load_track_loading(src.as_byte_source(), mem, &g_loading, &error);
    g_loading_src                        = src.as_byte_source();
    g_loading_bps                        = args->vgm_loading_bps;
    if (track == nullptr) {
        std::fprintf(stderr, "%s: %s\n", args->play_file_path, error);
        std::exit(1);
    }
    play_vgm_player(args, bus, pool, *track, static_cast<uint32_t>(file.size()));
}

// Модуль трекера чипа загрузчиком платы: журнал VGM в PSRAM трека, раскладка AY - ACB.
// search - модуль ищется внутри файла, как на плате после отказа загрузчиков песен.
void play_chiptune(const AppArgs* args, soundsinth::memory::TrackMemory& mem, soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool, bool search) {
    load_rhythm(args);
    std::ifstream in(args->play_file_path, std::ios::binary);
    static std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    soundsinth::io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
    const char* error = nullptr;
    soundsinth::chiptune::Track t;
    const soundsinth::chiptune::SongPick pick{args->song, args->song_seconds, args->song_fade};
    const auto load = args->vgm_loading_bps < 0 ? &soundsinth::chiptune::load_track : &soundsinth::chiptune::load_track_start;
    if (!load(src.as_byte_source(), mem, args->ay_stereo, args->ay_ym, t, &error, nullptr, nullptr, search, pick)) {
        std::fprintf(stderr, "%s: %s\n", args->play_file_path, error != nullptr ? error : "no chip module inside the file");
        std::exit(1);
    }
    std::printf("chiptune: %s %x.%x, module at %u, %u frames, log %u B\n", t.format, static_cast<unsigned>(t.version >> 8),
                static_cast<unsigned>((t.version >> 4) & 0xfu), static_cast<unsigned>(t.at), static_cast<unsigned>(t.frames),
                static_cast<unsigned>(t.log_bytes));
    if (t.packer != nullptr) std::printf("chiptune: unpacked %s\n", t.packer);
    if (args->save_log != nullptr) {
        FILE* f = std::fopen(args->save_log, "wb");
        if (f != nullptr) {
            std::fwrite(t.player->data(), 1, t.log_bytes, f);
            std::fclose(f);
        }
    }
    g_tricks     = t.tricks;
    g_conversion = t.conversion;
    play_vgm_player(args, bus, pool, *t.player, static_cast<uint32_t>(file.size()));
}

static void play_vgm_player(const AppArgs* args, soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool, soundsinth::vgm::Player& vgm,
                            uint32_t file_bytes) {
    const soundsinth::vgm::Info& info = vgm.info();
    std::printf("vgm: version %x.%02x, %u bytes, %.1f s%s, chip memory %u B\n", static_cast<unsigned>(info.version >> 8),
                static_cast<unsigned>(info.version & 0xffu), static_cast<unsigned>(file_bytes), static_cast<double>(info.total_samples) / kSampleRate,
                info.loop_start != 0 ? " with a loop" : "", static_cast<unsigned>(soundsinth::vgm::Player::memory_need(info)));
    for (uint32_t i = 0; i < info.count; i++) {
        std::printf("vgm: chip %s%s at %u Hz, volume %u/256, SSG %u/256\n", soundsinth::vgm::chip_name(info.chips[i].kind),
                    info.chips[i].second ? " (second)" : "", static_cast<unsigned>(info.chips[i].clock), static_cast<unsigned>(info.chips[i].volume),
                    static_cast<unsigned>(info.chips[i].ssg_volume));
    }
    if (info.unsupported != nullptr) std::printf("vgm: %s is in the file and stays silent\n", info.unsupported);
    char tag[3][48];
    const bool named = vgm.tag(0, tag[0], sizeof(tag[0])) | vgm.tag(2, tag[1], sizeof(tag[1])) | vgm.tag(4, tag[2], sizeof(tag[2]));
    if (named) std::printf("vgm: \"%s\" - %s (%s)\n", tag[0], tag[1], tag[2]);
    static soundsinth::audio::SoundSource source;
    source.self       = &vgm;
    source.render_add = +[](void* self, int32_t* l, int32_t* r, uint32_t n) {
        loading_before_render(n);
        static_cast<soundsinth::vgm::Player*>(self)->render_add(l, r, n);
    };
    bus.start_track();
    bus.add_source(&source);
    bus.set_highpass_hz(g_highpass_hz >= 0 ? static_cast<uint32_t>(g_highpass_hz) : soundsinth::audio::MixBus::kHighpassHz, soundsinth::engine::kSampleRateHz);
    bus_auto_volume(bus, false);
    const uint32_t frames = args->seconds_explicit ? static_cast<uint32_t>(args->seconds * kSampleRate) : soundsinth::vgm::track_frames(vgm);
    // Конец трека, как на плате: последние секунды гаснут.
    if (!args->seconds_explicit) {
        bus.set_end_frame(frames);
        bus.set_end_fade(soundsinth::vgm::track_fade_frames(vgm));
    }
    if (args->wav_path) {
        render_to_wav(bus, args->wav_path, frames);
        std::printf("bus: clipped=%u run=%u%s\n", static_cast<unsigned>(bus.clipped_frames()), static_cast<unsigned>(bus.longest_clip_run()),
                    vgm.broken() ? ", the log stops at an unknown command" : "");
        std::printf("vgm: FM pieces %.1f per batch of 64\n", vgm.fm_pieces() * 64.0 / frames);
        print_shown(vgm);
        if (g_loading != nullptr)
            std::printf("vgm: loading %u of %u bytes, starved batches %u%s\n", static_cast<unsigned>(soundsinth::vgm::loading_file_bytes(*g_loading)),
                        static_cast<unsigned>(soundsinth::vgm::loading_file_size(*g_loading)), static_cast<unsigned>(vgm.starved()),
                        soundsinth::vgm::loading_bad(*g_loading) ? ", the file is damaged" : "");
    } else {
        play_live(bus, pool, static_cast<double>(frames) / kSampleRate);
    }
    std::exit(0);
}

// MP3 загрузчиком платы: кольцо в PSRAM трека, поток и декодер в арене.
// Файл на ПК читается мгновенно: перед каждым куском рендера кольцо
// пополняется досыта, как у хоста, который всегда успевает.
void play_mp3(const AppArgs* args, soundsinth::memory::TrackMemory& mem, soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool) {
    std::ifstream in(args->play_file_path, std::ios::binary);
    static std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    static soundsinth::io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
    const char* error                 = nullptr;
    soundsinth::mp3::Track* const mp3 = soundsinth::mp3::load_track(src.as_byte_source(), mem, &error);
    if (mp3 == nullptr) {
        std::fprintf(stderr, "%s: %s\n", args->play_file_path, error);
        std::exit(1);
    }
    const soundsinth::mp3::Header& h = mp3->first;
    std::printf("mp3: %u Hz, %u kbps, %s, %u bytes, ID3 %u B, %.1f s, decoder %u B\n", static_cast<unsigned>(h.hz), static_cast<unsigned>(h.kbps),
                h.channels == 1 ? "mono" : "stereo", static_cast<unsigned>(file.size()), static_cast<unsigned>(mp3->audio_start),
                static_cast<double>(mp3->total_frames) / kSampleRate, static_cast<unsigned>(soundsinth::mp3::Stream::work_bytes()));
    if (mp3->tags[0][0] != '\0' || mp3->tags[1][0] != '\0') std::printf("mp3: \"%s\" - %s (%s, %s)\n", mp3->tags[0], mp3->tags[1], mp3->tags[2], mp3->tags[4]);
    static soundsinth::audio::SoundSource source;
    source.self       = mp3;
    source.render_add = +[](void* self, int32_t* l, int32_t* r, uint32_t n) {
        auto* const t = static_cast<soundsinth::mp3::Track*>(self);
        while (soundsinth::mp3::feed(*t, src.as_byte_source())) {
        }
        t->stream.render_add(l, r, n);
    };
    bus.start_track();
    bus.add_source(&source);
    bus.set_highpass_hz(g_highpass_hz >= 0 ? static_cast<uint32_t>(g_highpass_hz) : soundsinth::audio::MixBus::kHighpassHz, soundsinth::engine::kSampleRateHz);
    bus_auto_volume(bus, false);
    // Длина без --seconds - оценка по заголовку; конец не затухает: у файла
    // свой.
    const uint32_t frames = args->seconds_explicit ? static_cast<uint32_t>(args->seconds * kSampleRate) : mp3->total_frames;
    if (args->wav_path) {
        render_to_wav(bus, args->wav_path, frames);
        std::printf("bus: clipped=%u run=%u; mp3: decoded %u frames, starved %u\n", static_cast<unsigned>(bus.clipped_frames()),
                    static_cast<unsigned>(bus.longest_clip_run()), static_cast<unsigned>(mp3->stream.frames_decoded()),
                    static_cast<unsigned>(mp3->stream.starved()));
    } else {
        play_live(bus, pool, static_cast<double>(frames) / kSampleRate);
    }
    std::exit(0);
}

} // namespace pc::app
