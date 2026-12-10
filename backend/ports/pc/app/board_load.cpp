// SPDX-License-Identifier: MIT
// Загрузка как на плате (--board-load): план, префетч, догрузка под звук.
#include "board_load.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>

#include "core/midi/midi.h"
#include "core/sequencer/song_duration.h"
#include "core/sequencer/tracker_engine.h"
#include "player/load/session_loader.h"
#include "player/state/playback.h"

#include "app.h"

namespace pc::app {

namespace {

// Сколько байт источника стоит сэмпл: у .mid - сжатый прогон банка (так
// он лежит во флеше или на карте), у трекеров - исходник в файле.
uint32_t board_sample_cost(const BoardLoad& b, uint16_t idx) {
    const auto& sd = b.song->samples[idx];
    if (b.format == player::load::TrackFormat::Midi) {
        const uint32_t bs = sd.file_offset;
        return bs < g_bank.header->sample_count ? g_bank.samples[bs].pcm_packed_bytes : 0u;
    }
    const uint32_t bps = (sd.resident_encoding == soundsinth::model::ResidentEncoding::Raw8) ? 1u : 2u;
    return sd.source_length_samples * sd.channels * bps;
}

bool board_load_sample(void* user, uint16_t idx, const char** reason_out) {
    auto* b = static_cast<BoardLoad*>(user);
    return player::load::load_track_sample(b->format, b->src->as_byte_source(), *b->mem, *b->song, idx, reason_out);
}

} // namespace

void board_tick_observer(void* user, uint16_t order_pos, const uint16_t* indices, uint8_t count) {
    auto* b                                                   = static_cast<BoardLoad*>(user);
    uint32_t words[player::load::kProgressiveMaxSamples / 32] = {};
    for (uint8_t i = 0; i < count; ++i) {
        if (indices[i] < player::load::kProgressiveMaxSamples) words[indices[i] / 32u] |= 1u << (indices[i] % 32u);
    }
    for (uint32_t w = 0; w < player::load::kProgressiveMaxSamples / 32; ++w) {
        b->in_use_bits[w].store(words[w], std::memory_order_release);
    }
    b->order_pos = order_pos;
}

// Перед каждым куском рендера: сколько байт источник успел отдать за этот
// кусок, столько и догрузить. Бюджет не копится дольше секунды: пауза в
// плане не даёт права потом прочитать мегабайт мгновенно.
void board_per_block(void* user, uint32_t frames) {
    auto* b = static_cast<BoardLoad*>(user);
    if (b->engine != nullptr) {
        const uint32_t m = b->engine->triggers_without_sample();
        if (m > b->last_miss) b->miss_by_pos[b->order_pos & 0xffu] += m - b->last_miss;
        b->last_miss = m;
    }
    b->frames        += frames;
    b->budget_bytes  += b->bytes_per_frame * frames;
    const double cap  = b->bytes_per_frame * kSampleRate;
    if (b->budget_bytes > cap) b->budget_bytes = cap;
    // Ширина карты - платы: сэмплы от kSamplesInUseBits читатель считает
    // занятыми навсегда, и вытеснение их не трогает (evict_capped).
    const player::load::SamplesInUse in_use{b->in_use_bits, player::state::kSamplesInUseBits};
    b->pl.no_eviction = player::load::progressive_eviction_blocked(b->position_goes_back, b->total_frames, b->frames);
    while (b->budget_bytes > 0.0) {
        uint16_t idx  = 0;
        const auto st = player::load::progressive_load_next(b->pl, *b->mem, b->order_pos, in_use, &board_load_sample, b, &idx);
        if (st == player::load::ProgressiveStep::Waiting) break;
        if (st == player::load::ProgressiveStep::Done) {
            if (!b->done_at_frame) b->done_at_frame = b->frames;
            break;
        }
        b->budget_bytes -= board_sample_cost(*b, idx);
        if (st == player::load::ProgressiveStep::Loaded) {
            ++b->loaded_bg;
            const uint16_t first = idx < player::load::kProgressiveMaxSamples ? b->pl.plan_first_use[idx] : player::load::kSampleNeverUsed;
            if (first != player::load::kSampleNeverUsed && b->order_pos > first) {
                ++b->late;
                b->late_positions += b->order_pos - first;
            }
        }
    }
}

// Фазы A-C оркестратора платы: память трека как на плате, метаданные без
// PCM (run_session_load тем же путём), план, префетч первых позиций. Фаза
// D - под звук, board_per_block.
bool board_prepare(const AppArgs* args, std::vector<uint8_t>& file_bytes, soundsinth::memory::TrackMemory& mem, soundsinth::model::Song& song,
                   const char** error_out, BoardLoad& b) {
    const SongFormat fmt = song_format_from_extension(args->play_file_path);
    std::ifstream in(args->play_file_path, std::ios::binary);
    if (!in) {
        *error_out = "could not open the file";
        return false;
    }
    file_bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());

    if (fmt == SongFormat::Midi) {
        if (!g_bank.valid()) {
            *error_out = ".mid needs a bank: --bank file.ssb";
            return false;
        }
        player::load::session_loader_set_bank(&g_bank);
        // Больше 15 МБ во флеш платы не встаёт - такой банк лежит на карте, и
        // его таблицы отнимают у трека хвост PSRAM (main.cpp платы).
        if (g_bank_bytes.size() > 15u * 1024u * 1024u) {
            soundsinth::memory::psram_set_track_bytes(mem.psram, soundsinth::memory::kBankTableOffset);
        }
    }
    static soundsinth::io::MemoryByteSource* src = nullptr;
    delete src;
    src    = new soundsinth::io::MemoryByteSource(file_bytes.data(), static_cast<uint32_t>(file_bytes.size()));
    b.src  = src;
    b.mem  = &mem;
    b.song = &song;
    player::load::SessionLoadResult load;
    // Время фаз - как у платы: по ним видно, сколько стоит разбор с проходом
    // длительности и сколько - план. Общим временем прогона это не мерить:
    // загрузка тонет в рендере.
    // Массивы плана - фазе A: план собирается проходом длительности, второго
    // обхода песни не нужно. Как на плате.
    player::load::progressive_attach_plan(b.pl, b.plan_mem);
    const auto phase_a_t0 = std::chrono::steady_clock::now();
    if (!player::load::run_session_load(src->as_byte_source(), mem, song, load, /*metadata_only=*/true, player::load::plan_arrays_of(b.pl), &b.pl.use_map)) {
        if (error_out) *error_out = load.error;
        return false;
    }
    const uint32_t phase_a_us =
        static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - phase_a_t0).count());
    b.format             = load.format;
    b.position_goes_back = load.duration.position_goes_back;
    b.total_frames       = load.total_frames;
    b.pl.no_eviction     = true; // префетч идёт до звука: отыгравших ещё нет

    uint16_t prefetch_positions = player::load::kPrefetchOrderPositions;
    if (b.format == player::load::TrackFormat::Midi) {
        const uint32_t seconds = args->prefetch_seconds != 0 ? args->prefetch_seconds : SOUNDSINTH_MIDI_PREFETCH_SECONDS;
        const uint16_t by_time = soundsinth::midi::order_positions_in_frames(seconds * kSampleRate);
        if (by_time > prefetch_positions) prefetch_positions = by_time;
        b.pl.lead_positions = by_time;
        std::printf("prefetch horizon: %u s -> %u order positions\n", (unsigned)seconds, (unsigned)by_time);
    }
    const player::load::SamplesInUse none{b.in_use_bits, player::state::kSamplesInUseBits};
    uint32_t phase_b_us = 0;
    if (song.sample_count <= player::load::kProgressiveMaxSamples) {
        const auto phase_b_t0 = std::chrono::steady_clock::now();
        const player::load::PlaybackPlan plan =
            load.plan_usable ? player::load::plan_split_prefetch(song, b.pl.plan_indices, load.plan_count, b.pl.plan_first_use, prefetch_positions,
                                                                 player::load::LoadOrder::ByFile)
                             : player::load::plan_playback_order(song, mem.psram, b.pl.plan_indices, player::load::kProgressiveMaxSamples, b.pl.plan_last_use,
                                                                 player::load::LoadOrder::ByFile, prefetch_positions, b.pl.plan_first_use);
        phase_b_us      = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - phase_b_t0).count());
        b.pl.plan_count = plan.count;
        player::load::progressive_plan_changed(b.pl);
        b.prefetch_count = plan.prefetch_count;
        while (b.pl.plan_next < b.prefetch_count) {
            const auto st = player::load::progressive_load_next(b.pl, mem, 0, none, &board_load_sample, &b);
            if (st == player::load::ProgressiveStep::Failed) ++b.prefetch_failed;
            if (st == player::load::ProgressiveStep::Waiting || st == player::load::ProgressiveStep::Done) break;
        }
    } else {
        // Как у платы: сэмплов больше, чем помещается в план, - всё до старта.
        for (uint16_t i = 0; i < song.sample_count; ++i)
            board_load_sample(&b, i, nullptr);
    }
    const uint32_t kbps = args->load_kbps ? args->load_kbps : (b.format == player::load::TrackFormat::Midi ? 1000u : 200u);
    b.bytes_per_frame   = double(kbps) * 1024.0 / kSampleRate;
    std::printf("board-load: track memory %u KB, plan %u samples, prefetch %u (%u positions, did not fit %u), "
                "lookahead %u pos., source %u KB/s\n",
                (unsigned)(uint32_t(soundsinth::memory::psram_sample_page_count(mem.psram)) * soundsinth::memory::kPsramPageBytes / 1024u),
                (unsigned)b.pl.plan_count, (unsigned)b.prefetch_count, (unsigned)prefetch_positions, (unsigned)b.prefetch_failed, (unsigned)b.pl.lead_positions,
                (unsigned)kbps);
    std::printf("board-load: phase A %u us (parse and duration), phase B %u us (plan)\n", (unsigned)phase_a_us, (unsigned)phase_b_us);
    return true;
}

void board_report(const BoardLoad& board, const soundsinth::engine::TrackerEngine& engine) {
    // Сводка: чего трек не дождался. Сэмпл, загруженный после позиции своей
    // первой ноты, до неё молчал; не влезший молчит весь трек.
    std::printf("board-load: loaded under audio %u, late %u (on average by %.1f positions), "
                "did not fit %u (of them in prefetch %u), evicted %u, left in the plan %u; "
                "plan finished loading at %.1f s, notes without a sample %u\n",
                (unsigned)board.loaded_bg, (unsigned)board.late, board.late ? double(board.late_positions) / board.late : 0.0, (unsigned)board.pl.plan_failed,
                (unsigned)board.prefetch_failed, (unsigned)board.pl.evicted, (unsigned)(board.pl.plan_count - board.pl.plan_next),
                board.done_at_frame ? double(board.done_at_frame) / kSampleRate : -1.0, (unsigned)engine.triggers_without_sample());
    std::printf("board-load: reloaded after eviction %u, eviction capped %u, rescan cursor %u of %u\n", (unsigned)board.pl.reloaded,
                (unsigned)board.pl.evict_capped, (unsigned)board.pl.plan_rescan, (unsigned)board.pl.plan_count);
    // Последние 16 ненайденных сэмплов (кольцо движка): видно, один
    // ли сэмпл теряется раз за разом или каждый раз новый.
    const uint32_t miss = engine.triggers_without_sample();
    if (miss != 0) {
        std::printf("board-load: last missing samples:");
        const uint32_t show = miss < 16u ? miss : 16u;
        for (uint32_t k = 0; k < show; ++k) {
            std::printf(" %u", (unsigned)engine.missing_sample(miss - 1u - k));
        }
        std::printf("\n");
        // Первая и последняя позиции этих сэмплов по плану: при
        // last меньше позиции молчащей ноты план и воспроизведение
        // видят разные ячейки.
        std::printf("board-load: plan says (sample first/last):");
        for (uint32_t k = 0; k < show; ++k) {
            const uint16_t ix = engine.missing_sample(miss - 1u - k);
            if (ix >= player::load::kProgressiveMaxSamples) continue;
            std::printf(" %u:%u/%u", (unsigned)ix, (unsigned)board.pl.plan_first_use[ix], (unsigned)board.pl.plan_last_use[ix]);
        }
        std::printf(" | order pos at the end %u\n", (unsigned)board.order_pos);
        std::printf("board-load: silent notes by order position:");
        for (uint32_t p2 = 0; p2 < 256; ++p2) {
            if (board.miss_by_pos[p2] != 0) std::printf(" %u:%u", (unsigned)p2, (unsigned)board.miss_by_pos[p2]);
        }
        std::printf("\n");
    }
}

} // namespace pc::app
