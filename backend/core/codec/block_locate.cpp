// SPDX-License-Identifier: MIT
#include "core/codec/block_locate.h"

#include <cstring>

namespace soundsinth::codec::dpcm8 {

namespace {
constexpr uint32_t kBlockDpcm8Bytes    = kCheckpointIntervalSamples; // байт на отсчёт
constexpr uint32_t kCheckpointsPerPage = memory::kPsramPageBytes / sizeof(Dpcm8Checkpoint);
} // namespace

Dpcm8Checkpoint read_checkpoint(memory::PsramStore& psram, uint16_t checkpoint_first_page, uint32_t block_index) {
    const uint32_t page_offset   = block_index / kCheckpointsPerPage;
    const uint32_t index_in_page = block_index % kCheckpointsPerPage;
    const uint16_t page          = memory::psram_page_advance(psram, checkpoint_first_page, page_offset);
    Dpcm8Checkpoint cp{};
    std::memcpy(&cp, memory::psram_page_ptr(psram, page) + index_in_page * sizeof(Dpcm8Checkpoint), sizeof(Dpcm8Checkpoint));
    return cp;
}

BlockPosition locate_block(memory::PsramStore& psram, uint16_t first_page, uint16_t checkpoint_first_page, uint32_t block_index) {
    BlockPosition pos;
    if (block_index != 0 && checkpoint_first_page != memory::kPageChainEnd) {
        pos.state = read_checkpoint(psram, checkpoint_first_page, block_index);
    } // block_index == 0 или точек нет: старт с Dpcm8State{}, уже в pos.state

    const uint32_t page_offset   = block_index / kBlocksPerPage;
    const uint32_t block_in_page = block_index % kBlocksPerPage;
    pos.page                     = memory::psram_page_advance(psram, first_page, page_offset);
    pos.byte_offset              = static_cast<uint16_t>(block_in_page * kBlockDpcm8Bytes);
    return pos;
}

} // namespace soundsinth::codec::dpcm8
