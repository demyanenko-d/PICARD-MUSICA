// SPDX-License-Identifier: MIT
// Загрузка песни трекера или .mid и сэмплов по плану.

#include <cstdio>
#include <cstring>
#include <fstream>

#include "core/io/memory_byte_source.h"
#include "core/midi/midi.h"
#include "core/tracker/it.h"
#include "core/tracker/mod.h"
#include "core/tracker/s3m.h"
#include "core/tracker/xm.h"
#include "player/load/sample_prefetch.h"
#include "player/load/session_loader.h"

#include "app.h"

namespace pc::app {

bool ends_with_ci(const std::string& path, const char* suffix) {
    const size_t n = std::strlen(suffix);
    if (path.size() < n) return false;
    for (size_t i = 0; i < n; ++i) {
        if (std::tolower(static_cast<unsigned char>(path[path.size() - n + i])) != suffix[i]) return false;
    }
    return true;
}

SongFormat song_format_from_extension(const std::string& path) {
    if (ends_with_ci(path, ".mod")) return SongFormat::Mod;
    if (ends_with_ci(path, ".s3m")) return SongFormat::S3m;
    if (ends_with_ci(path, ".xm")) return SongFormat::Xm;
    if (ends_with_ci(path, ".it")) return SongFormat::It;
    if (ends_with_ci(path, ".mid") || ends_with_ci(path, ".midi")) return SongFormat::Midi;
    return SongFormat::Unknown;
}

// file_bytes принадлежит вызывающему коду. Song::patterns/samples/
// instruments живут в mem.resident и собираются загрузчиком из file_bytes
// во время этого вызова; io::MemoryByteSource читает file_bytes по
// указателю только здесь, после возврата он уже не нужен.
bool load_song(const char* path, std::vector<uint8_t>& file_bytes, soundsinth::memory::TrackMemory& mem, soundsinth::model::Song& song, const char** error_out,
               bool metadata_only) {
    const std::string path_str(path);
    const SongFormat fmt = song_format_from_extension(path_str);
    if (fmt == SongFormat::Unknown) {
        *error_out = "unknown file extension (expected .mod/.s3m/.xm/.it/.mid)";
        return false;
    }

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        *error_out = "could not open the file";
        return false;
    }
    file_bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());

    soundsinth::io::MemoryByteSource mbs(file_bytes.data(), static_cast<uint32_t>(file_bytes.size()));
    const auto src = mbs.as_byte_source();
    switch (fmt) {
        case SongFormat::Mod:
            return soundsinth::tracker::mod::load(src, mem, song, error_out);
        case SongFormat::S3m:
            return soundsinth::tracker::s3m::load(src, mem, song, error_out);
        case SongFormat::Xm:
            return soundsinth::tracker::xm::load(src, mem, song, error_out);
        case SongFormat::It:
            return soundsinth::tracker::it::load(src, mem, song, error_out);
        case SongFormat::Midi:
            if (!g_bank.valid()) {
                *error_out = ".mid needs a bank: --bank file.ssb";
                return false;
            }
            {
                const bool ok = soundsinth::midi::load(src, static_cast<uint32_t>(file_bytes.size()), mem, g_bank, song, error_out, metadata_only);
                // Эти две строки разбирают скрипты замеров - формат не менять. Печатаются и при отказе: мерить надо и невлезающие.
                const auto& st = soundsinth::midi::last_load_stats();
                if (st.layers_known) {
                    std::printf("midi: instr %u, samples %u, keymap %u, env %u -> arena ~%u B\n", unsigned(st.instruments), unsigned(st.samples),
                                unsigned(st.keymap_ranges), unsigned(st.envelopes), unsigned(st.arena_bytes));
                }
                if (st.psram_known) {
                    std::printf("midi: PSRAM pages free %u, samples need %u KB, patterns %u KB\n", unsigned(st.free_pages), unsigned(st.samples_need_kb),
                                unsigned(st.patterns_kb));
                }
                if (st.steals || st.off_delay_lost || st.vib_lost || st.tempo_deferred || st.tempo_dropped) {
                    std::printf("midi: losses - steals %u, note-off without delay %u, vibrato %u, tempo deferred %u, "
                                "past the tempo map %u\n",
                                unsigned(st.steals), unsigned(st.off_delay_lost), unsigned(st.vib_lost), unsigned(st.tempo_deferred),
                                unsigned(st.tempo_dropped));
                }
                if (st.notes_bend_late) {
                    std::printf("midi: delayed notes on a channel with another bend %u\n", unsigned(st.notes_bend_late));
                }
                if (st.note_restacks) {
                    std::printf("midi: key restacks onto their own channel %u\n", unsigned(st.note_restacks));
                }
                if (st.notes_over_cap || st.notes_no_zone) {
                    std::printf("midi: silent notes - over 511 instruments %u, no zone in the bank %u\n", unsigned(st.notes_over_cap),
                                unsigned(st.notes_no_zone));
                }
                return ok;
            }
        case SongFormat::Unknown:
            return false;
    }
    return false;
}

// Сэмплы - по плану, как на плате: план строится обходом строк трека, и
// сэмпл, которого в нём нет, на плате не зазвучит вовсе.
//
// Грузить всё подряд было бы проще, но это прячет дыры в планировщике.
// Именно так и вышло: у .mid не стало упакованных паттернов, планировщик
// начал возвращать пустой план, а рендер на ПК этого не заметил - он уже
// держал все сэмпла в памяти. На плате трек играл бы тишину.
bool load_planned_samples(SongFormat fmt, soundsinth::io::ByteSource src, soundsinth::memory::TrackMemory& mem, const soundsinth::model::Song& song,
                          uint16_t& loaded_out, uint16_t& failed_out) {
    using player::load::TrackFormat;
    TrackFormat tf = TrackFormat::None;
    switch (fmt) {
        case SongFormat::Midi:
            tf = TrackFormat::Midi;
            break;
        case SongFormat::It:
            tf = TrackFormat::It;
            break;
        case SongFormat::Xm:
            tf = TrackFormat::Xm;
            break;
        case SongFormat::S3m:
            tf = TrackFormat::S3m;
            break;
        case SongFormat::Mod:
            tf = TrackFormat::Mod;
            break;
        case SongFormat::Unknown:
            return false;
    }
    static uint16_t plan_indices[4096];
    static uint16_t plan_last_use[4096];
    const player::load::PlaybackPlan plan = player::load::plan_playback_order(song, mem.psram, plan_indices, 4096, plan_last_use);
    loaded_out                            = 0;
    failed_out                            = 0;
    for (uint16_t i = 0; i < plan.count; ++i) {
        if (player::load::load_track_sample(tf, src, mem, song, plan_indices[i])) {
            ++loaded_out;
        } else {
            ++failed_out;
        }
    }
    return true;
}

} // namespace pc::app
