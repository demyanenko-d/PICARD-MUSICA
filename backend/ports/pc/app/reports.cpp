// SPDX-License-Identifier: MIT
// Сводки ПК-плеера: префетч, очередь догрузки, загрузка трека, нагрузка рендера.

#include <cmath>
#include <cstdio>
#include <cstring>

#include "core/codec/pattern_packer.h"
#include "core/codec/pattern_reader.h"
#include "core/memory/scratch_arena.h"
#include "core/midi/midi.h"
#include "core/sequencer/tracker_engine.h"
#include "core/tracker/load_stats.h"
#include "core/voice/voice.h"
#include "player/load/sample_prefetch.h"

#include "app.h"

namespace pc::app {

namespace {

void report_unused_samples(soundsinth::memory::TrackMemory& mem, const soundsinth::model::Song& song) {
    // Проходим все паттерны и разрешаем каждую ячейку (инструмент, нота)
    // в сэмпл так же, как движок на триггере. Всё, что осталось
    // непомеченным, - память, занятая зря.
    static bool used[4096];
    std::memset(used, 0, sizeof(used));
    soundsinth::model::PatternCell cells[SOUNDSINTH_MAX_CHANNELS];
    for (uint16_t p = 0; p < song.pattern_count; ++p) {
        const auto& pat = song.patterns[p];
        if (pat.psram_offset == soundsinth::model::Pattern::kInvalidOffset || pat.channel_count == 0) continue;
        soundsinth::codec::PatternReader reader(soundsinth::memory::psram_pattern_ptr(mem.psram, pat.psram_offset), pat.row_count, pat.channel_count);
        for (uint16_t r = 0; r < pat.row_count; ++r) {
            reader.read_row(r, cells);
            for (uint8_t c = 0; c < pat.channel_count; ++c) {
                if (cells[c].instrument == 0 || cells[c].note > 119) continue;
                const uint8_t ii = static_cast<uint8_t>(cells[c].instrument - 1);
                if (ii >= song.instrument_count) continue;
                const auto& ins = song.instruments[ii];
                uint16_t si     = 0xFFFF;
                for (uint8_t q = 0; q < ins.note_to_sample_range_count; ++q) {
                    if (soundsinth::model::keymap_range_start(ins.note_to_sample_ranges[q]) > cells[c].note) break;
                    si = ins.note_to_sample_ranges[q].sample_index;
                }
                if (si < song.sample_count && si < 4096) used[si] = true;
            }
        }
    }
    // Сколько записей сэмпла делят один прогон PCM. Байты от этого не
    // удваиваются (цепочка страниц общая), но каждый дубль занимает слот
    // каталога и запись SampleDescriptor.
    uint32_t uniq = 0, dups = 0;
    for (uint16_t si = 0; si < song.sample_count; ++si) {
        const uint16_t bs = static_cast<uint16_t>(song.samples[si].file_offset);
        if (bs >= g_bank.header->sample_count) continue;
        bool seen = false;
        for (uint16_t sj = 0; sj < si; ++sj) {
            const uint16_t bj = static_cast<uint16_t>(song.samples[sj].file_offset);
            if (bj < g_bank.header->sample_count && g_bank.samples[bj].pcm_offset == g_bank.samples[bs].pcm_offset) {
                seen = true;
                break;
            }
        }
        if (seen)
            ++dups;
        else
            ++uniq;
    }
    std::printf("run duplicates: records %u, distinct runs %u, duplicates %u (%.1f%%), catalog %u\n", (unsigned)song.sample_count, (unsigned)uniq,
                (unsigned)dups, song.sample_count ? 100.0 * double(dups) / double(song.sample_count) : 0.0,
                (unsigned)soundsinth::memory::kSampleCacheCatalogCapacity);
    uint32_t n_unused = 0, bytes_unused = 0, bytes_all = 0;
    for (uint16_t si = 0; si < song.sample_count; ++si) {
        const uint16_t bs  = static_cast<uint16_t>(song.samples[si].file_offset);
        const uint32_t b   = bs < g_bank.header->sample_count ? g_bank.samples[bs].pcm_bytes : 0;
        bytes_all         += b;
        if (si >= 4096 || !used[si]) {
            ++n_unused;
            bytes_unused += b;
        }
    }
    std::printf("spare samples: %u of %u, %u KB of %u (%.1f%%)\n", (unsigned)n_unused, (unsigned)song.sample_count, (unsigned)(bytes_unused / 1024),
                (unsigned)(bytes_all / 1024), bytes_all ? 100.0 * double(bytes_unused) / double(bytes_all) : 0.0);
}

} // namespace

// То же, что делает плата: план по паттернам, затем префетч первых N
// позиций, дальше играем. Фоновой догрузки здесь нет нарочно: нужен
// снимок того, чем располагает движок в первые секунды.
void report_prefetch(const AppArgs& args, soundsinth::memory::TrackMemory& mem, soundsinth::model::Song& song) {
    static uint16_t plan_indices[4096];
    static uint16_t plan_last_use[4096];
    const player::load::PlaybackPlan plan =
        player::load::plan_playback_order(song, mem.psram, plan_indices, 4096, plan_last_use, player::load::LoadOrder::ByFile, args.prefetch_positions);
    const uint16_t plan_count     = plan.count;
    const uint16_t prefetch_count = plan.prefetch_count;
    uint16_t loaded = 0, failed = 0;
    std::FILE* rep = args.sample_report ? std::fopen(args.sample_report, "w") : nullptr;
    if (rep) std::fprintf(rep, "pos\tsample\tbank\tbytes\trun\ttotal\n");
    for (uint16_t i = 0; i < prefetch_count; ++i) {
        const char* why   = nullptr;
        const uint16_t si = plan_indices[i];
        const uint16_t bs = static_cast<uint16_t>(song.samples[si].file_offset);
        const bool ok     = soundsinth::midi::load_sample_from_bank(mem, g_bank, song, si, &why);
        if (ok)
            ++loaded;
        else
            ++failed;
        if (rep && bs < g_bank.header->sample_count) {
            std::fprintf(rep, "%u\t%u\t%u\t%u\t%u\t%s\n", (unsigned)i, (unsigned)si, (unsigned)bs, (unsigned)g_bank.samples[bs].pcm_bytes,
                         (unsigned)g_bank.samples[bs].pcm_offset, ok ? "loaded" : "DID NOT FIT");
        }
    }
    if (rep) std::fclose(rep);
    std::printf("prefetch: %u of %u planned samples (%u positions), failed %u; %u in the track\n", (unsigned)prefetch_count, (unsigned)plan_count,
                (unsigned)args.prefetch_positions, (unsigned)failed, (unsigned)song.sample_count);
}

void report_load_plan(const AppArgs& args, soundsinth::memory::TrackMemory& mem, const soundsinth::model::Song& song) {
    // --- Очередь догрузки против порядка игры ---
    //
    // Плата грузит план строго по очереди и держит упреждение: если у
    // головы очереди первое использование дальше, чем pos + lead, загрузка
    // встаёт целиком (session_orchestrator.cpp, load_next_planned_sample).
    // А план отсортирован по смещению в файле, со временем первой ноты это
    // не связано. Поэтому один сэмпл из далёкого будущего, лежащий в файле
    // рано, задерживает всех, кто нужен сейчас.
    //
    // Расчёт: очередь доходит до k-й записи не раньше позиции
    // max(доход[k-1], first[k] - lead). Время самого чтения не моделируем -
    // оно может только ухудшить результат.
    static uint16_t lp_idx[4096];
    static uint16_t lp_last[4096];
    static uint16_t lp_first[4096];
    uint16_t lp_prefetch        = 0;
    uint16_t prefetch_positions = player::load::kPrefetchOrderPositions;
    uint16_t lead               = 0;
    const bool is_mid           = std::strstr(args.play_file_path, ".mid") != nullptr || std::strstr(args.play_file_path, ".MID") != nullptr;
    if (is_mid) {
        const uint16_t by_time = soundsinth::midi::order_positions_in_frames(SOUNDSINTH_MIDI_PREFETCH_SECONDS * soundsinth::engine::kSampleRateHz);
        if (by_time > prefetch_positions) prefetch_positions = by_time;
        lead = by_time;
    }
    for (uint8_t pass = 0; pass < 2; ++pass) {
        const player::load::LoadOrder order   = pass == 0 ? player::load::LoadOrder::ByFile : player::load::LoadOrder::ByPlayback;
        const player::load::PlaybackPlan plan = player::load::plan_playback_order(song, mem.psram, lp_idx, 4096, lp_last, order, prefetch_positions, lp_first);
        const uint16_t n                      = plan.count;
        lp_prefetch                           = plan.prefetch_count;
        uint16_t reach                        = 0;
        unsigned late = 0, worst = 0, worst_idx = 0, worst_need = 0, worst_get = 0;
        unsigned long delay_sum = 0;
        for (uint16_t k = lp_prefetch; k < n; ++k) {
            const uint16_t si    = lp_idx[k];
            const uint16_t first = lp_first[si];
            if (first == player::load::kSampleNeverUsed) continue;
            const uint16_t ready = first > lead ? static_cast<uint16_t>(first - lead) : 0u;
            if (ready > reach) reach = ready;
            if (reach > first) {
                ++late;
                const unsigned d  = static_cast<unsigned>(reach - first);
                delay_sum        += d;
                if (d > worst) {
                    worst      = d;
                    worst_idx  = si;
                    worst_need = first;
                    worst_get  = reach;
                }
            }
        }
        std::printf("plan (%s): total %u, prefetch %u, lookahead %u -> late %u", pass == 0 ? "by file, as on the board" : "in playback order", (unsigned)n,
                    (unsigned)lp_prefetch, (unsigned)lead, late);
        if (late) {
            std::printf(", on average by %.1f positions, worst sample %u (needed at %u, arrives at %u)", (double)delay_sum / (double)late, worst_idx,
                        worst_need, worst_get);
        }
        std::printf("\n");
    }
}

void report_track(const AppArgs& args, soundsinth::memory::TrackMemory& mem, const soundsinth::model::Song& song, bool is_midi) {
    std::printf("playing %s (channels=%u, patterns=%u, tempo=%u, speed=%u)\n", args.play_file_path, song.channel_count, song.pattern_count, song.default_tempo,
                song.default_speed);
    // Сколько трек кладёт в резидентную арену; максимум по всей
    // библиотеке задаёт её размер.
    std::printf("arena: used %u of %u (samples=%u, instruments=%u)\n", (unsigned)soundsinth::memory::arena_used(mem.resident),
                (unsigned)soundsinth::memory::kResidentMetadataBytes, (unsigned)song.sample_count, (unsigned)song.instrument_count);
    // Что уходит хосту в метаданных трека.
    std::printf("meta: title \"%.32s\", program \"%.20s\", orders %u, midi tracks %u, ppqn %u, bpm %u\n", song.title, song.program, (unsigned)song.order_count,
                (unsigned)song.midi_header[0], (unsigned)song.midi_header[1], (unsigned)song.midi_header[2]);
    if (!is_midi) {
        // Потери загрузки трекерного файла: разбор и полная загрузка.
        const auto& ls    = soundsinth::tracker::g_tracker_load_stats;
        uint32_t resident = 0;
        for (uint16_t i = 0; i < song.sample_count; ++i) {
            if (soundsinth::memory::sample_cache_find(mem.sample_cache, i) != nullptr) ++resident;
        }
        std::printf("load: samples %u, resident %u, undecodable %u, dropped %u, failures %u", (unsigned)song.sample_count, (unsigned)resident,
                    (unsigned)ls.samples_nonresident, (unsigned)ls.samples_dropped, (unsigned)ls.samples_failed);
        if (ls.samples_failed != 0) {
            std::printf(" (first %u: %s)", (unsigned)ls.first_failed_sample, ls.first_failure ? ls.first_failure : "?");
        }
        std::printf(", sustain loops %u, autovibrato %u, cells unparsed %lu\n", (unsigned)ls.sustain_loops, (unsigned)ls.autovibrato,
                    (unsigned long)ls.effect_cells_dropped);
    }
    if (args.unused_samples) report_unused_samples(mem, song);
    std::printf("packer: dictionary %u B (%u cells), rows %u B, buffer %u, comparisons %u | scratch %u of %u\n", (unsigned)soundsinth::codec::g_max_dict_bytes,
                (unsigned)soundsinth::codec::g_max_dict_cells, (unsigned)soundsinth::codec::g_max_rows_bytes,
                (unsigned)soundsinth::memory::kPatternPackBufferBytes, (unsigned)soundsinth::codec::g_dict_compares,
                (unsigned)soundsinth::memory::g_max_scratch_used, (unsigned)soundsinth::memory::kLoaderScratchBytes);
}

void report_render(soundsinth::audio::MixBus& bus, const soundsinth::engine::TrackerEngine* engine, uint32_t total_frames, double render_s) {
    if (engine && total_frames > 0) {
        const double audio_s = static_cast<double>(total_frames) / kSampleRate;
        std::printf("load: render %.2f s for %.2f s of audio = %.4f of real time\n"
                    "          slot peak in the mix %u (sounding cap %u), budget at the end %u, unlisted=%u "
                    "demand_peak=%u "
                    "tails_dropped=%u queue=%u/%u full=%u\n",
                    render_s, audio_s, render_s / audio_s, (unsigned)engine->peak_active_voice_count(), (unsigned)SOUNDSINTH_MAX_VOICES,
                    (unsigned)engine->voice_budget(), (unsigned)engine->voices_unlisted(), (unsigned)engine->voice_demand_peak(),
                    (unsigned)engine->tails_dropped(), (unsigned)engine->voice_queue_peak(), (unsigned)soundsinth::engine::kVoiceQueueCapacity,
                    (unsigned)engine->voice_queue_full());
        if (engine->wave_tail_started() != 0) {
            const unsigned started = (unsigned)engine->wave_tail_started();
            const unsigned cut     = (unsigned)engine->wave_tail_cut_note() + (unsigned)engine->wave_tail_cut_move();
            std::printf("wave fade: started %u, cut %u (%.2f%%) - by a note %u, by an NNA move %u\n", started, cut, 100.0 * cut / started,
                        (unsigned)engine->wave_tail_cut_note(), (unsigned)engine->wave_tail_cut_move());
        }
        std::printf("bus: clipped=%u run=%u jumps=%u max=%u soft=%u\n", (unsigned)bus.clipped_frames(), (unsigned)bus.longest_clip_run(), (unsigned)bus.jumps(),
                    (unsigned)bus.max_jump(), (unsigned)bus.soft_clipped_frames());
    }

    // Разовая статистика "продекодировано, но выброшено до интерполяции"
    // (см. voice.h) для всего трека: total_frames уже отрендерен выше,
    // счётчики глобальные с момента старта процесса - для одиночного
    // --render-wav это и нужно.
    if (engine) {
        const soundsinth::engine::VoiceDebugCounters vdc = soundsinth::engine::voice_debug_counters();
        const uint32_t decode_calls                      = vdc.decode_calls;
        // step_clamps обязан быть 0: иначе шаг упёрся в потолок.
        std::printf("decode: total=%u, of them dropped BEFORE interpolation: dpcm8=%u (%.1f%%), direct=%u (%.1f%%),"
                    " jumps=%u, step cap=%u\n",
                    decode_calls, vdc.discarded_dpcm8, decode_calls ? 100.0 * vdc.discarded_dpcm8 / decode_calls : 0.0, vdc.discarded_direct,
                    decode_calls ? 100.0 * vdc.discarded_direct / decode_calls : 0.0, vdc.direct_jumps, vdc.step_clamps);
        std::printf("pitch: step recomputes %u\n", vdc.pitch_recalcs);

        // Сколько работал лимитер. Без этой строки его вмешательство не видно:
        // он тихо снимает децибелы, и на плотном материале зажатие в 8 дБ
        // выглядит как "банк тише".
        {
            const uint32_t lf = bus.limited_frames();
            const uint32_t mg = bus.min_gain_q15();
            if (lf) {
                std::printf("limiter: frames under gain reduction %u (%.2f%%), deepest by %.1f dB\n", lf,
                            100.0 * double(lf) / double(total_frames ? total_frames : 1u), 20.0 * std::log10(double(mg) / 32768.0));
            }
        }
    }
}

} // namespace pc::app
