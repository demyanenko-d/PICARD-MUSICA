// SPDX-License-Identifier: MIT
#include "player/load/sample_prefetch.h"

#include <algorithm>

#include "platform/compiler.h"

#include "core/codec/pattern_reader.h"
#include "core/voice/voice.h" // voice_note_step

namespace player::load {

using soundsinth::model::kMaxPatternChannels;
using soundsinth::model::note_is_real;
using soundsinth::model::Pattern;
using soundsinth::model::PatternCell;
using soundsinth::model::resolve_sample_index;
using soundsinth::model::SampleLookup;
using soundsinth::model::Song;

namespace {

// Вставками по [begin, end): ключ - file_offset - origin с оборотом uint32,
// то есть сначала смещения от origin вперёд, затем до него.
void sort_by_key(uint16_t* indices, uint16_t begin, uint16_t end, const Song& song, uint32_t origin) {
    const auto key_of = [&](uint16_t idx) { return song.samples[idx].file_offset - origin; };
    for (uint16_t i = static_cast<uint16_t>(begin + 1); i < end; ++i) {
        const uint16_t v   = indices[i];
        const uint32_t key = key_of(v);
        uint16_t j         = i;
        while (j > begin && key_of(indices[j - 1]) > key) {
            indices[j] = indices[j - 1];
            --j;
        }
        indices[j] = v;
    }
}

// Досортировка по стратегии. ByPlayback не сортируется: порядок первого
// появления и есть заказ. ByFile: префетч [0, prefetch) и хвост
// [prefetch, count) порознь, состав префетча не меняется; хвост - от
// смещения последнего сэмпла префетча вперёд, затем с начала файла.
void sort_plan_parts(const Song& song, uint16_t* indices, uint16_t prefetch, uint16_t count, LoadOrder order) {
    if (order != LoadOrder::ByFile) return;
    sort_by_key(indices, 0, prefetch, song, 0);
    const uint32_t tail_origin = prefetch > 0 ? song.samples[indices[prefetch - 1]].file_offset : 0u;
    sort_by_key(indices, prefetch, count, song, tail_origin);
}

// Сэмпл, который звучит в ячейке. Инструмент канала переносится: нота без
// номера инструмента играет прежним инструментом канала.
// false - ноты нет, сэмпл не найден или пуст (грузить нечего).
bool sample_of_cell(const Song& song, uint16_t& last_instrument, const PatternCell& cell, uint16_t* sample_out, uint8_t* note_out = nullptr) {
    if (cell.instrument != 0) last_instrument = cell.instrument;
    if (!note_is_real(cell.note)) return false;
    uint8_t resolved_note = cell.note;
    if (resolve_sample_index(song, last_instrument, cell.note, sample_out, &resolved_note) != SampleLookup::Found) return false;
    if (note_out != nullptr) *note_out = resolved_note;
    return song.samples[*sample_out].length_samples != 0;
}

// n позиций массива - "не звучит"; nullptr - массива нет.
void mark_never_used(uint16_t* use, uint16_t n) {
    if (use == nullptr) return;
    for (uint16_t i = 0; i < n; ++i) {
        use[i] = kSampleNeverUsed;
    }
}

// Массивы плана одного прохода; last_use и first_use - по номеру сэмпла,
// границу их длины проверяет вызывающий.
struct PlanOut {
    uint16_t* indices;
    uint16_t capacity;
    uint16_t* last_use;
    uint16_t* first_use; // nullptr - не нужен
};

// Сэмпл звучит на позиции pos: last_use - максимум, first_use - минимум по
// всем вхождениям; встречен впервые - в конец очереди, пока есть место.
void plan_note(const PlanOut& out, uint16_t& count, uint16_t sample, uint16_t pos) {
    const bool first_time = out.last_use[sample] == kSampleNeverUsed;
    if (first_time || pos > out.last_use[sample]) out.last_use[sample] = pos;
    if (out.first_use != nullptr && (first_time || pos < out.first_use[sample])) out.first_use[sample] = pos;
    if (first_time && count < out.capacity) out.indices[count++] = sample;
}

// Позиция order звучит: маркеры, битые номера, паттерн без строк и без
// каналов - нет. Одно условие на план и на границу префетча.
bool order_plays(const Song& song, uint16_t pat_index) {
    if (pat_index == soundsinth::model::kOrderSkip || pat_index >= song.pattern_count) return false;
    const Pattern& pat = song.patterns[pat_index];
    return (song.row_fetch != nullptr || pat.psram_offset != Pattern::kInvalidOffset) && pat.channel_count != 0;
}

} // namespace

PlaybackPlan plan_playback_order(const Song& song, soundsinth::memory::PsramStore& psram, uint16_t* indices_out, uint16_t capacity,
                                 uint16_t* last_use_order_pos_out, LoadOrder order, uint16_t prefetch_positions, uint16_t* first_use_order_pos_out) {
    if (indices_out == nullptr || last_use_order_pos_out == nullptr || capacity == 0) return {};

    mark_never_used(last_use_order_pos_out, song.sample_count);
    mark_never_used(first_use_order_pos_out, song.sample_count);

    // Строка на стеке, 512 байт: нужна на один вызов.
    PatternCell row[kMaxPatternChannels];

    // Инструмент канала переносится и через границы паттернов.
    uint16_t last_instrument[kMaxPatternChannels] = {};
    const PlanOut out{indices_out, capacity, last_use_order_pos_out, first_use_order_pos_out};

    uint16_t count              = 0;
    uint16_t playable_positions = 0;
    uint16_t prefetch_count     = 0;

    for (uint16_t pos = 0; pos < song.order_count; ++pos) {
        const uint16_t pat_index = song.order[pos];
        if (pat_index == soundsinth::model::kOrderEnd) break; // конец линейного содержимого песни
        // Строки может не быть в зоне паттернов вовсе: у .mid её делает
        // источник. Без этого план пуст, и на плате трек играет тишину.
        if (!order_plays(song, pat_index)) continue;
        const Pattern& pat = song.patterns[pat_index];

        // Граница префетча - по воспроизводимым позициям: маркеры и битые
        // индексы звук не задерживают и в префетч не входят.
        if (playable_positions == prefetch_positions) prefetch_count = count;
        ++playable_positions;

        const uint8_t channels = pat.channel_count < kMaxPatternChannels ? pat.channel_count : kMaxPatternChannels;
        // Читатель - на channels, а не на pat.channel_count: read_row пишет
        // столько ячеек, сколько ему сказано, а row - на kMaxPatternChannels.
        // Каналы в строке идут по порядку, остановка раньше конца безопасна.
        for (uint16_t r = 0; r < pat.row_count; ++r) {
            soundsinth::codec::read_song_row(song, psram, pat_index, r, channels, row);
            for (uint8_t ch = 0; ch < channels; ++ch) {
                uint16_t sample_idx = 0;
                if (!sample_of_cell(song, last_instrument[ch], row[ch], &sample_idx)) continue;

                // Паттерн может стоять в order несколько раз: last_use - по
                // последнему вхождению.
                plan_note(out, count, sample_idx, pos);
            }
        }
    }

    // Песня короче prefetch_positions: префетч - вся песня.
    if (playable_positions <= prefetch_positions) prefetch_count = count;

    // Префетч тоже по смещению: у Wild Commander прыжок вперёд на сотни
    // килобайт портит сэмплы, до 195 КБ проходит чисто.
    sort_plan_parts(song, indices_out, prefetch_count, count, order);
    return {count, prefetch_count};
}

void plan_collect_begin(PlanCollector& pc, const Song& song, uint16_t* indices_out, uint16_t capacity, uint16_t* last_use_order_pos_out,
                        uint16_t* first_use_order_pos_out) {
    pc           = PlanCollector{};
    pc.song      = &song;
    pc.indices   = indices_out;
    pc.last_use  = last_use_order_pos_out;
    pc.first_use = first_use_order_pos_out;
    pc.capacity  = capacity;
    // Массивы - на capacity элементов: дальше не пишется, даже если
    // сэмплов в песне больше.
    const uint16_t n = song.sample_count < capacity ? song.sample_count : capacity;
    mark_never_used(last_use_order_pos_out, n);
    mark_never_used(first_use_order_pos_out, n);
}

void plan_collect_row(void* user, const PatternCell* cells, uint8_t channel_count, uint16_t order_pos, uint32_t frame) {
    PlanCollector& pc = *static_cast<PlanCollector*>(user);
    if (pc.song == nullptr || cells == nullptr || pc.indices == nullptr || pc.last_use == nullptr) return;
    const Song& song = *pc.song;

    const uint8_t channels = channel_count < kMaxPatternChannels ? channel_count : kMaxPatternChannels;
    for (uint8_t ch = 0; ch < channels; ++ch) {
        uint16_t sample_idx = 0;
        uint8_t note        = 0;
        if (!sample_of_cell(song, pc.last_instrument[ch], cells[ch], &sample_idx, &note)) continue;
        if (sample_idx >= pc.capacity) continue; // за массивами плана

        if (pc.use_map != nullptr && pc.use_map->timing != nullptr && pc.last_use[sample_idx] == kSampleNeverUsed) {
            // Время в проходе только растёт: первая встреча - первая нота.
            SampleTiming& t    = pc.use_map->timing[sample_idx];
            t.first_frame      = frame;
            t.bytes_per_kframe = soundsinth::engine::voice_note_step(song.samples[sample_idx], note, song.frequency_model, song.quirks);
        }
        // Позиция в проходе может убывать (переход назад).
        plan_note(PlanOut{pc.indices, pc.capacity, pc.last_use, pc.first_use}, pc.count, sample_idx, order_pos);
        if (pc.use_map != nullptr) use_map_mark(*pc.use_map, sample_idx, order_pos);
    }
}

SOUNDSINTH_COLD void use_map_source_bytes(UseMap& m, const Song& song, const uint16_t* indices, uint16_t count) {
    if (m.timing == nullptr) return;
    for (uint16_t i = 0; i < count; ++i) {
        const soundsinth::model::SampleDescriptor& sd = song.samples[indices[i]];
        if (!soundsinth::model::sample_is_resident(sd)) continue; // не читается: байт 0
        uint32_t bytes = soundsinth::model::sample_source_bytes(sd);
        if (bytes == 0) {
            bytes = sd.source_length_samples * (soundsinth::model::sample_is_16bit(sd.encoding) ? 2u : 1u);
            for (uint16_t k = 0; k < song.sample_count; ++k) {
                const soundsinth::model::SampleDescriptor& other = song.samples[k];
                if (other.source_length_samples == 0 || other.file_offset <= sd.file_offset) continue;
                bytes = std::min(bytes, other.file_offset - sd.file_offset);
            }
        }
        SampleTiming& t = m.timing[indices[i]];
        t.source_bytes  = bytes;
        // Шаг - в хранимых отсчётах, у прореженного их вдвое меньше.
        const uint32_t stored = sd.decimated ? (sd.source_length_samples + 1u) / 2u : sd.source_length_samples;
        if (stored == 0) continue;
        const uint64_t rate = static_cast<uint64_t>(t.bytes_per_kframe) * (100u + kRateMarginPercent) / 100u * bytes / stored / 64u;
        t.bytes_per_kframe  = rate > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(rate);
    }
}

UseMap use_map_layout(uint16_t sample_count, uint16_t order_count) {
    UseMap m;
    if (sample_count == 0 || order_count == 0) return m;
    while ((static_cast<uint32_t>(order_count - 1u) >> m.shift) >= kUseMapBuckets) {
        ++m.shift;
    }
    m.buckets          = static_cast<uint16_t>(((order_count - 1u) >> m.shift) + 1u);
    m.words_per_sample = static_cast<uint8_t>((m.buckets + 31u) / 32u);
    m.sample_count     = sample_count;
    return m;
}

void use_map_mark(UseMap& m, uint16_t sample, uint16_t order_pos) {
    if (m.words == nullptr || sample >= m.sample_count) return;
    const uint32_t b = static_cast<uint32_t>(order_pos) >> m.shift;
    if (b >= m.buckets) return;
    m.words[static_cast<uint32_t>(sample) * m.words_per_sample + b / 32u] |= 1u << (b % 32u);
}

uint16_t use_map_distance(const UseMap& m, uint16_t sample, uint16_t order_pos) {
    if (m.words == nullptr || sample >= m.sample_count) return kUseMapNever;
    uint32_t from = static_cast<uint32_t>(order_pos) >> m.shift;
    if (from >= m.buckets) from = m.buckets - 1u;
    const uint32_t* w = m.words + static_cast<uint32_t>(sample) * m.words_per_sample;
    // Вперёд от from до конца, затем с начала до from: по слову за шаг.
    for (uint32_t pass = 0; pass < 2; ++pass) {
        const uint32_t begin = pass == 0 ? from : 0u;
        const uint32_t end   = pass == 0 ? m.buckets : from;
        for (uint32_t b = begin; b < end;) {
            uint32_t bits = w[b / 32u] >> (b % 32u);
            if (bits == 0u) {
                b = (b / 32u + 1u) * 32u; // пустой остаток слова - целиком
                continue;
            }
            // Сдвигом, а не счётом младших нулей: __builtin_ctz есть не у всех
            // компиляторов проекта.
            uint32_t hit = b;
            for (; (bits & 1u) == 0u; bits >>= 1) {
                ++hit;
            }
            if (hit >= end) break;
            return static_cast<uint16_t>(pass == 0 ? hit - from : m.buckets - from + hit);
        }
    }
    return kUseMapNever;
}

PlaybackPlan plan_split_prefetch(const Song& song, uint16_t* indices, uint16_t count, const uint16_t* first_use, uint16_t prefetch_positions, LoadOrder order) {
    if (indices == nullptr || first_use == nullptr) return {};
    // Граница - в сырых номерах order, как first_use: prefetch_positions
    // считает только звучащие позиции, и маркеры в начале order иначе
    // сдвигали бы её вперёд - сэмплы первых нот оставались за префетчем.
    uint16_t raw = 0;
    for (uint16_t played = 0; raw < song.order_count && played < prefetch_positions; ++raw) {
        if (song.order[raw] == soundsinth::model::kOrderEnd) break;
        if (order_plays(song, song.order[raw])) ++played;
    }
    // Устойчиво, вставкой: у ByPlayback порядок первого появления и есть
    // заказ, сортировки после нет. Раз на трек.
    uint16_t w = 0;
    for (uint16_t i = 0; i < count; ++i) {
        const uint16_t v  = indices[i];
        const uint16_t fu = first_use[v];
        if (fu == kSampleNeverUsed || fu >= raw) continue;
        for (uint16_t j = i; j > w; --j) {
            indices[j] = indices[j - 1];
        }
        indices[w++] = v;
    }
    sort_plan_parts(song, indices, w, count, order);
    return {count, w};
}

} // namespace player::load
