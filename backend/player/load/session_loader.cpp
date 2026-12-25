// SPDX-License-Identifier: MIT
#include "player/load/session_loader.h"

#include <cstring>
#include <iterator>
#include <new>
#include <type_traits>

#include "platform/compiler.h"

#include "core/midi/bank_reader.h"
#include "core/sequencer/song_duration.h"
#if SOUNDSINTH_WITH_MIDI
#include "core/midi/midi.h"
#endif
#if SOUNDSINTH_WITH_TRACKER
#include "core/tracker/it.h"
#include "core/tracker/mod.h"
#include "core/tracker/s3m.h"
#include "core/tracker/xm.h"
#include "core/tracker/pack_file_pcm.h"
#endif
#include "player/load/sample_prefetch.h"

namespace player::load {

namespace memory = soundsinth::memory;

namespace {

using LoadFn       = bool (*)(soundsinth::io::ByteSource, memory::TrackMemory&, soundsinth::model::Song&, const char**, bool);
using LoadSampleFn = bool (*)(soundsinth::io::ByteSource, memory::TrackMemory&, const soundsinth::model::Song&, uint16_t, const char**);

struct Loader {
    TrackFormat format;
    const char* name;
    LoadFn load;
    LoadSampleFn load_sample;
};

// Указатель: Bank - вид на блоб, который живёт снаружи; на ПК банк ставит
// ключ --bank.
const soundsinth::midi::bank::Bank* s_bank = nullptr;

#if SOUNDSINTH_WITH_MIDI
// Переходник под общую сигнатуру таблицы. У MIDI своё: размер файла
// (берётся из источника) и банк.
bool midi_load(soundsinth::io::ByteSource src, memory::TrackMemory& mem, soundsinth::model::Song& out, const char** error_out, bool metadata_only) {
    // Сигнатура проверяется до банка: иначе на плате без банка каждый
    // .it и .mod получал бы первой строкой отказа "instrument bank not flashed".
    uint8_t head[4] = {};
    if (!src.seek(src.self, 0) || src.read(src.self, head, sizeof(head)) != sizeof(head) || !soundsinth::midi::sniff(head, sizeof(head))) {
        if (error_out != nullptr) *error_out = "no MThd signature";
        return false;
    }
    if (s_bank == nullptr || !s_bank->valid()) {
        if (error_out != nullptr) *error_out = "instrument bank not flashed, nothing to play .mid with";
        return false;
    }
    const uint32_t len = src.size ? src.size(src.self) : 0;
    return soundsinth::midi::load(src, len, mem, *s_bank, out, error_out, metadata_only);
}

// Догрузка сэмпла .mid из банка, ByteSource не нужен, источник
// трека не участвует.
//
// Плата грузит трек в две фазы, метаданные отдельно от PCM, и сэмплы .mid
// попадают в PSRAM только через этот вызов.
bool midi_load_sample(soundsinth::io::ByteSource, memory::TrackMemory& mem, const soundsinth::model::Song& song, uint16_t index, const char** error_out) {
    if (s_bank == nullptr || !s_bank->valid()) {
        if (error_out != nullptr) *error_out = "instrument bank not flashed";
        return false;
    }
    return soundsinth::midi::load_sample_from_bank(mem, *s_bank, song, index, error_out);
}
#endif

#if !SOUNDSINTH_WITH_MIDI || !SOUNDSINTH_WITH_TRACKER
// Формат не входит в сборку (SOUNDSINTH_WITH_*): строка таблицы на месте,
// номера форматов не сдвигаются.
bool not_built(soundsinth::io::ByteSource, memory::TrackMemory&, soundsinth::model::Song&, const char** error_out, bool) {
    if (error_out != nullptr) *error_out = "format not in this build";
    return false;
}
bool not_built_sample(soundsinth::io::ByteSource, memory::TrackMemory&, const soundsinth::model::Song&, uint16_t, const char** error_out) {
    if (error_out != nullptr) *error_out = "format not in this build";
    return false;
}
#endif

// Порядок - от самой специфичной сигнатуры к самой широкой (MOD в конце).
constexpr Loader kLoaders[] = {
#if SOUNDSINTH_WITH_MIDI
    {TrackFormat::Midi, "MIDI", &midi_load, &midi_load_sample},
#else
    {TrackFormat::Midi, "MIDI", &not_built, &not_built_sample},
#endif
#if SOUNDSINTH_WITH_TRACKER
    {TrackFormat::It, "IT", &soundsinth::tracker::it::load, &soundsinth::tracker::it::load_sample_pcm},
    {TrackFormat::Xm, "XM", &soundsinth::tracker::xm::load, &soundsinth::tracker::load_sample_pcm},
    {TrackFormat::S3m, "S3M", &soundsinth::tracker::s3m::load, &soundsinth::tracker::load_sample_pcm},
    {TrackFormat::Mod, "MOD", &soundsinth::tracker::mod::load, &soundsinth::tracker::load_sample_pcm},
#else
    {TrackFormat::It, "IT", &not_built, &not_built_sample},     {TrackFormat::Xm, "XM", &not_built, &not_built_sample},
    {TrackFormat::S3m, "S3M", &not_built, &not_built_sample},   {TrackFormat::Mod, "MOD", &not_built, &not_built_sample},
#endif
};
static_assert(std::size(kLoaders) == kLoaderCount, "kLoaderCount is the number of loaders in kLoaders");

// Загрузчик формата f - kLoaders[f - 1].
constexpr bool loaders_in_format_order() {
    for (uint8_t i = 0; i < kLoaderCount; ++i) {
        if (static_cast<uint8_t>(kLoaders[i].format) != i + 1) return false;
    }
    return true;
}
static_assert(loaders_in_format_order(), "kLoaders are in TrackFormat order");

// Карта позиций - блоком страниц PSRAM после заморозки, до первого
// сэмпла: страницы вернёт смена трека. false - места нет.
bool take_use_map(memory::PsramStore& psram, const soundsinth::model::Song& song, UseMap& out) {
    out                  = use_map_layout(song.sample_count, song.order_count);
    const uint32_t words = use_map_bytes(out);
    if (words == 0) return false;
    // Сроки - за картой. У .mid старт считается по времени, сэмплы из банка.
    const uint32_t timing          = soundsinth::model::is_midi_rules(song.quirks) ? 0u : song.sample_count * static_cast<uint32_t>(sizeof(SampleTiming));
    const uint32_t bytes           = words + timing;
    const uint32_t pages           = memory::psram_pages_for(bytes);
    const memory::PsramBlock block = memory::psram_alloc(psram.alloc, static_cast<uint16_t>(pages));
    if (!block.valid()) {
        out = UseMap{};
        return false;
    }
    out.words = reinterpret_cast<uint32_t*>(psram.base + static_cast<uint32_t>(block.first) * memory::kPsramPageBytes);
    std::memset(out.words, 0, bytes);
    if (timing != 0) out.timing = reinterpret_cast<SampleTiming*>(out.words + words / sizeof(uint32_t));
    return true;
}

// Итог отказа: ни один формат не подошёл, в error - последняя непустая
// причина попыток (самая широкая сигнатура отказала последней).
bool fail(SessionLoadResult& result) {
    result.error = "unknown file format (not MIDI/IT/XM/S3M/MOD)";
    for (const char* e : result.attempt_errors) {
        if (e != nullptr) result.error = e;
    }
    return false;
}

// Проход длительности со сбором плана: один раз, по уже выбранному
// загрузчику. Заказ карты позиций, буфер сценариев, решение plan_usable.
// Встроен: кадр run_session_load - самый глубокий путь стека Core1.
SOUNDSINTH_ALWAYS_INLINE void measure_and_plan(soundsinth::model::Song& out_song, memory::TrackMemory& mem, SessionLoadResult& result, const PlanArrays& plan,
                                               UseMap* use_map_out) {
    uint8_t* duration_scratch = memory::scratch_take(mem.scratch, memory::Scratch::DurationPass, memory::kDurationPassBytes);
    PlanCollector collector;
    // Сэмплов больше ёмкости массивов - плана нет: массивы last_use и
    // first_use идут по номеру сэмпла, и запись ушла бы за буфер
    // загрузчика (за ним PsramStore). Такой трек грузится целиком.
    const bool collect = plan.indices != nullptr && out_song.sample_count <= kProgressiveSamplesMax;
    if (collect) {
        plan_collect_begin(collector, out_song, plan.indices, kProgressiveSamplesMax, plan.last_use, plan.first_use);
        if (use_map_out != nullptr && take_use_map(mem.psram, out_song, *use_map_out)) collector.use_map = use_map_out;
    }
    // Буфер не влез - прохода нет, длительность неизвестна (0): трек играет,
    // конец определяется по song_ended.
    const bool walked = duration_scratch != nullptr;
    if (walked) {
        result.total_frames = soundsinth::engine::compute_song_total_frames(out_song, mem.psram, duration_scratch, memory::kDurationPassBytes, &result.duration,
                                                                            collect ? &plan_collect_row : nullptr, &collector);
        memory::scratch_leave(mem.scratch, memory::Scratch::DurationPass);
    }
    // Проход неполон - план неполон: сэмплы непройденного хвоста в нём не
    // отмечены, и вытеснение сочло бы их отыгравшими.
    result.plan_usable =
        collect && walked &&
        (result.duration.stop == soundsinth::engine::DurationStop::Repeat || result.duration.stop == soundsinth::engine::DurationStop::SongEnd);
    result.plan_count = result.plan_usable ? collector.count : 0u;
    if (use_map_out == nullptr) return;
    if (!result.plan_usable) *use_map_out = UseMap{};
    use_map_source_bytes(*use_map_out, out_song, plan.indices, result.plan_count);
}

// Дескрипторы сэмплов, инструменты и keymap трекера - из PSRAM в арену, если
// влезают с запасом под догрузку сэмплов и ревербератор. Тик читает их на
// каждом голосе и запуске ноты; в PSRAM - через кэш XIP, где их строки к
// тику вытесняют сэмплы голосов. Не влезли - остаются в PSRAM. .mid и живой
// MIDI не трогаются: под их худший случай арена и уменьшена.
uint32_t hot_metadata_to_arena(soundsinth::model::Song& song, memory::TrackMemory& mem) {
    using soundsinth::model::Instrument;
    using soundsinth::model::KeymapRange;
    using soundsinth::model::SampleDescriptor;
    if (soundsinth::model::is_midi_rules(song.quirks)) return 0;
    uint32_t ranges = 0;
    for (uint32_t i = 0; i < song.instrument_count; ++i) {
        if (song.instruments[i].note_to_sample_ranges != nullptr) ranges += song.instruments[i].note_to_sample_range_count;
    }
    const size_t bytes   = sizeof(SampleDescriptor) * song.sample_count + sizeof(Instrument) * song.instrument_count + sizeof(KeymapRange) * ranges;
    const size_t reserve = memory::kSampleRepackBufferBytes > memory::kPlayScratchBytes ? memory::kSampleRepackBufferBytes : memory::kPlayScratchBytes;
    if (bytes == 0 || memory::arena_free(mem.resident) < bytes + reserve + 3u * memory::kArenaBaseAlign) return 0;
    auto* samples =
        static_cast<SampleDescriptor*>(memory::arena_alloc_array(mem.resident, song.sample_count, sizeof(SampleDescriptor), alignof(SampleDescriptor)));
    auto* instruments = static_cast<Instrument*>(memory::arena_alloc_array(mem.resident, song.instrument_count, sizeof(Instrument), alignof(Instrument)));
    auto* keymap      = static_cast<KeymapRange*>(memory::arena_alloc_array(mem.resident, ranges, sizeof(KeymapRange), alignof(KeymapRange)));
    if (samples == nullptr || instruments == nullptr || keymap == nullptr) return 0; // проверено выше
    std::memcpy(samples, song.samples, sizeof(SampleDescriptor) * song.sample_count);
    std::memcpy(instruments, song.instruments, sizeof(Instrument) * song.instrument_count);
    for (uint32_t i = 0; i < song.instrument_count; ++i) {
        Instrument& ins = instruments[i];
        if (ins.note_to_sample_ranges == nullptr) continue;
        std::memcpy(keymap, ins.note_to_sample_ranges, sizeof(KeymapRange) * ins.note_to_sample_range_count);
        ins.note_to_sample_ranges  = keymap;
        keymap                    += ins.note_to_sample_range_count;
    }
    song.samples     = samples;
    song.instruments = instruments;
    return static_cast<uint32_t>(bytes);
}

} // namespace

const char* session_loader_name(uint8_t i) {
    return i < kLoaderCount ? kLoaders[i].name : "?";
}

void session_loader_set_bank(const soundsinth::midi::bank::Bank* bank) {
    s_bank = bank;
}

bool run_session_load(soundsinth::io::ByteSource src, memory::TrackMemory& mem, soundsinth::model::Song& out_song, SessionLoadResult& result,
                      bool metadata_only, const PlanArrays& plan, UseMap* use_map_out) {
    result = SessionLoadResult{};
    if (use_map_out != nullptr) *use_map_out = UseMap{};
    // Цикл только выбирает формат; проход длительности идёт один раз, после.
    bool matched = false;
    for (uint8_t i = 0; i < kLoaderCount && !matched; ++i) {
        const Loader& loader = kLoaders[i];
        memory::track_memory_reset_for_new_track(mem);
        // Song заново: на плате один g_song на все треки, загрузчик пишет
        // только свои поля (иначе XM после IT наследует ChnPan, ChnVol,
        // сведение ModPlug). На месте, без копии 312 байт на стеке Core1.
        static_assert(std::is_trivially_destructible_v<soundsinth::model::Song>, "Song is constructed over the previous one");
        new (&out_song) soundsinth::model::Song();
        if (!src.seek(src.self, 0)) {
            result.attempt_errors[i] = "could not seek the file to the start";
            continue;
        }
        if (loader.load(src, mem, out_song, &result.attempt_errors[i], metadata_only)) {
            result.attempt_errors[i] = nullptr;
            result.format            = loader.format;
            matched                  = true;
        }
    }
    if (!matched) return fail(result);
    measure_and_plan(out_song, mem, result, plan, use_map_out);
    // После прохода длительности: его буфер и упаковщик паттернов отпущены.
    result.meta_in_arena = hot_metadata_to_arena(out_song, mem);
    return true;
}

// Без повтора, намеренно: повтор читает сэмпл заново, а у Wild Commander
// прыжок назад - перемотка файла в начало и посекторное чтение вперёд. На файле
// в 6 МБ это десятки секунд на каждый прыжок, и догрузка встаёт при живом
// звуке. Повтор после вытеснения (фоновая догрузка) дешёв: место
// проверяется до чтения, не влезающий сэмпл отказывает, не читая.
bool load_track_sample(TrackFormat format, soundsinth::io::ByteSource src, memory::TrackMemory& mem, const soundsinth::model::Song& song, uint16_t sample_index,
                       const char** reason_out) {
    const uint8_t f = static_cast<uint8_t>(format);
    if (f == 0 || f > kLoaderCount) {
        if (reason_out != nullptr) *reason_out = "unknown track format";
        return false;
    }
    return kLoaders[f - 1].load_sample(src, mem, song, sample_index, reason_out);
}

} // namespace player::load
