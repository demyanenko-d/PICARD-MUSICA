// SPDX-License-Identifier: MIT
#pragma once

// Упаковка одного паттерна загрузчика в PSRAM - общая обвязка MOD, S3M, XM
// и IT вокруг PatternPacker; строки заполняет формат.

#include <cstdint>

#include "core/codec/pattern_packer.h"
#include "core/memory/track_memory.h"
#include "core/model/song.h"

namespace soundsinth::tracker {

// Буфер сценария PatternPack на время упаковки: всё свободное, но не больше
// kPatternPackBufferBytes (буфер и арена - один пул). fill_row(row) кладёт
// строку в cells (channel_count ячеек упаковщика) и возвращает nullptr или
// причину отказа. Успех - out.row_count и out.psram_offset, nullptr; отказ -
// причина, буфер остаётся занятым: его снимает отказ всей загрузки.
template <typename FillRow>
const char* pack_pattern(memory::TrackMemory& mem, uint16_t row_count, uint8_t channel_count, model::PatternCell* cells, model::Pattern& out,
                         FillRow&& fill_row) {
    uint32_t pack_bytes = 0;
    uint8_t* pack_buf   = memory::scratch_take_upto(mem.scratch, memory::Scratch::PatternPack, memory::kPatternPackBufferBytes, pack_bytes);
    if (!pack_buf) return "resident memory overflowed (packer buffer)";
    codec::PatternPacker packer(pack_buf, pack_bytes, row_count, channel_count);
    for (uint32_t row = 0; row < row_count; ++row) {
        if (const char* e = fill_row(row)) return e;
        if (!packer.add_row(cells)) return "pattern does not fit the packer buffer";
    }
    const uint32_t offset = packer.finish(mem.psram);
    memory::scratch_leave(mem.scratch, memory::Scratch::PatternPack);
    if (offset == memory::kPsramAllocFailed) return "PSRAM pattern area overflowed";
    out.row_count    = row_count;
    out.psram_offset = offset;
    return nullptr;
}

} // namespace soundsinth::tracker
