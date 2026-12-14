// SPDX-License-Identifier: MIT
#include "core/codec/pattern_reader.h"

#include "platform/hot_path.h"
#include "util/le_bytes.h"

#include "core/codec/pattern_cell_codec.h"

namespace soundsinth::codec {

// В SRAM: зовётся из тика секвенсора; выборка кода из флеша на каждой
// строке отнимала бы QMI у чтения сэмплов.
SOUNDSINTH_HOT_PATH_ATTR("pattern_read_row")
void PatternReader::read_row(uint16_t row, model::PatternCell* cells_out) const {
    if (row >= row_count_) {
        for (uint32_t ch = 0; ch < channel_count_; ++ch) {
            cells_out[ch] = model::PatternCell{};
        }
        return;
    }

    const uint8_t* dict = data_ + util::le16(data_ + kDictOffsetPos);
    const uint8_t* p    = data_ + util::le16(data_ + row_offset_pos(row));
    // Маска 64 бита - двумя словами: 64-битный сдвиг на Cortex-M33 - семь
    // команд на канал.
    static_assert(kRowMaskBytes == 8, "the mask is two words");
    const uint32_t mask_lo  = util::le32(p);
    const uint32_t mask_hi  = util::le32(p + 4);
    p                      += kRowMaskBytes;

    for (uint32_t ch = 0; ch < channel_count_; ++ch) {
        const uint32_t bits = ch < 32 ? mask_lo : mask_hi;
        if (((bits >> (ch & 31u)) & 1u) == 0) {
            cells_out[ch] = model::PatternCell{};
            continue;
        }
        const uint16_t idx  = util::le16(p);
        p                  += kCellIndexBytes;
        cells_out[ch]       = decode_cell(dict + static_cast<uint32_t>(idx) * kEncodedCellBytes);
    }
}

// В SRAM, как и read_row: зовут тик секвенсора и упреждение сэмплов.
SOUNDSINTH_HOT_PATH_ATTR("pattern_read_row")
void read_song_row(const model::Song& song, memory::PsramStore& psram, uint16_t pattern_idx, uint16_t row, uint8_t channels, model::PatternCell* cells_out) {
    const model::Pattern& pat = song.patterns[pattern_idx];
    if (song.row_fetch == nullptr && pat.psram_offset != model::Pattern::kInvalidOffset && channels > 0) {
        PatternReader(memory::psram_track_ptr(psram, pat.psram_offset), pat.row_count, channels).read_row(row, cells_out);
        return;
    }
    for (uint8_t ch = 0; ch < channels; ++ch) {
        cells_out[ch] = model::PatternCell{};
    }
    // Строку делает источник (у .mid - конвертер из файла): в зоне
    // паттернов её нет вовсе.
    if (song.row_fetch != nullptr) song.row_fetch(pattern_idx, row, cells_out, channels);
}

} // namespace soundsinth::codec
