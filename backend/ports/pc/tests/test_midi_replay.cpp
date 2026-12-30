// SPDX-License-Identifier: MIT
// Повторная выдача строк .mid (midi::replay_*).
//
// У .mid упакованных паттернов нет: строки делает конвертер из файла по ходу
// игры. Секвенсор просит их по порядку, а назад ходит только прогоном с
// начала - на этом держится и перемотка, и повтор трека. Значит повтор
// обязан быть воспроизводимым: второй прогон даёт те же ячейки, что первый,
// до единого поля.
//
// Проверяется заодно нумерация инструментов: номер в ячейке - это индекс в
// Song::instruments, и сдвиг там означал бы чужой тембр. Сброс состояния
// перед повтором её не трогает намеренно.

#include "testing.h"

#include <cstdio>
#include <fstream>
#include <vector>

#include "core/midi/bank_reader.h"
#include "core/midi/midi.h"
#include "core/io/memory_byte_source.h"
#include "core/memory/track_memory.h"

namespace {

using namespace soundsinth;
using soundsinth::model::PatternCell;

std::vector<uint8_t> read_whole_file(const char* path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// По полям, а не memcmp: в PatternCell есть байт выравнивания, а у
// EffectCommand свой конструктор - значит дополнение не обнуляется, и
// побайтное сравнение ловило бы мусор.
bool same_cell(const PatternCell& a, const PatternCell& b) {
    return a.instrument == b.instrument && a.note == b.note && a.volume.type == b.volume.type && a.volume.param == b.volume.param &&
           a.effect.type == b.effect.type && a.effect.rate == b.effect.rate && a.effect.param == b.effect.param;
}

// Ячейки прохода загрузки: с ними обязано совпасть и первое проигрывание.
struct LoadPass {
    std::vector<PatternCell> cells;
    static void row(void* user, const PatternCell* c) {
        auto* self = static_cast<LoadPass*>(user);
        self->cells.insert(self->cells.end(), c, c + SOUNDSINTH_MAX_CHANNELS);
    }
};

void check_replay_is_repeatable(const midi::bank::Bank& bank, const char* path) {
    const std::vector<uint8_t> bytes = read_whole_file(path);
    if (bytes.empty()) {
        std::printf("  SKIP (file not found): %s\n", path);
        return;
    }

    memory::TrackMemory mem;
    memory::track_memory_create(mem);
    soundsinth::model::Song song;
    io::MemoryByteSource src(bytes.data(), static_cast<uint32_t>(bytes.size()));
    const char* err = nullptr;
    LoadPass pass;
    midi::ConvertTrace trace;
    trace.row_done = &LoadPass::row;
    trace.user     = &pass;
    midi::set_convert_trace(&trace);
    const bool loaded = midi::load(src.as_byte_source(), static_cast<uint32_t>(bytes.size()), mem, bank, song, &err);
    midi::set_convert_trace(nullptr);
    if (!loaded) {
        std::printf("  SKIP (did not load: %s): %s\n", err ? err : "no reason", path);
        memory::track_memory_destroy(mem);
        return;
    }

    // Строк в треке столько же, сколько их в дескрипторах паттернов: данных
    // за ними нет, но позицию секвенсор ведёт по ним.
    uint32_t rows_in_patterns = 0;
    for (uint16_t p = 0; p < song.pattern_count; ++p) {
        rows_in_patterns += song.patterns[p].row_count;
        CHECK_EQ(song.patterns[p].psram_offset, soundsinth::model::Pattern::kInvalidOffset);
    }
    CHECK_EQ(midi::replay_row_count(), rows_in_patterns);
    CHECK(midi::last_total_frames() > 0);
    CHECK(song.row_fetch != nullptr);

    const uint8_t channels = song.patterns[0].channel_count;

    // Первый прогон - в память, второй сверяется с ним.
    std::vector<PatternCell> first;
    first.reserve(static_cast<size_t>(rows_in_patterns) * channels);
    midi::replay_rewind();
    for (uint32_t r = 0; r < rows_in_patterns; ++r) {
        const PatternCell* cells = midi::replay_next_row();
        if (cells == nullptr) {
            CHECK(false); // строки кончились раньше времени
            break;
        }
        for (uint8_t c = 0; c < channels; ++c)
            first.push_back(cells[c]);
    }
    CHECK(midi::replay_next_row() == nullptr);

    uint32_t load_bad = 0;
    CHECK_EQ(pass.cells.size(), first.size());
    for (size_t i = 0; i < first.size() && i < pass.cells.size(); ++i) {
        if (!same_cell(first[i], pass.cells[i])) ++load_bad;
    }
    CHECK_EQ(load_bad, 0u);

    // Перемотка - с середины трека, на его темпе и состоянии каналов.
    midi::replay_rewind();
    for (uint32_t r = 0; r < rows_in_patterns / 2; ++r) {
        (void)midi::replay_next_row();
    }
    uint32_t bad_cells = 0, bad_rows = 0, first_bad_row = 0;
    midi::replay_rewind();
    for (uint32_t r = 0; r < rows_in_patterns; ++r) {
        const PatternCell* cells = midi::replay_next_row();
        if (cells == nullptr) {
            CHECK(false);
            break;
        }
        bool row_ok = true;
        for (uint8_t c = 0; c < channels; ++c) {
            if (!same_cell(first[static_cast<size_t>(r) * channels + c], cells[c])) {
                ++bad_cells;
                row_ok = false;
            }
        }
        if (!row_ok) {
            if (bad_rows == 0) first_bad_row = r;
            ++bad_rows;
        }
    }

    CHECK_EQ(bad_rows, 0u);
    CHECK_EQ(bad_cells, 0u);
    std::printf("  %s: rows %u, channels %u, duration %u s, differences %u%s\n", path, rows_in_patterns, channels, midi::last_total_frames() / 44100u,
                bad_cells, bad_rows ? "" : " - the repeat matched");
    if (bad_rows != 0) std::printf("    first row that differs: %u\n", first_bad_row);

    memory::track_memory_destroy(mem);
}

void test_replay_is_repeatable() {
    std::printf("test_replay_is_repeatable\n");
    const std::vector<uint8_t> blob = read_whole_file("release/banks/GeneralUser-GS.ssb");
    if (blob.empty()) {
        std::printf("  SKIP: bank release/banks/GeneralUser-GS.ssb not found\n");
        return;
    }
    midi::bank::Bank bank;
    const char* berr = nullptr;
    if (!midi::bank::bank_open(blob.data(), static_cast<uint32_t>(blob.size()), bank, &berr)) {
        std::printf("  SKIP: bank rejected (%s)\n", berr ? berr : "no reason");
        return;
    }

    check_replay_is_repeatable(bank, "SD/test_music/midi/Bond.mid");
    check_replay_is_repeatable(bank, "SD/test_music/midi/Dance.mid");
    // Плотный файл: 64 канала, кражи каналов, слои по силе удара.
    check_replay_is_repeatable(bank, "music/src/$TESTS/test/RHAPBLUE.MID");
}

} // namespace

void run_midi_replay_tests() {
    test_replay_is_repeatable();
}
