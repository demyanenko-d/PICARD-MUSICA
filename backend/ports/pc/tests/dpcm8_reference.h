// SPDX-License-Identifier: MIT
#pragma once

// Dpcm8 в тестах: подача неизменяемых отсчётов упаковщику и эталон упаковки.

#include <algorithm>
#include <cstdint>
#include <vector>

#include "core/codec/dpcm8.h"
#include "core/codec/sample_pack.h"
#include "core/memory/psram_store.h"

// add_samples вправе портить свой буфер.
inline bool feed_samples(soundsinth::codec::SamplePacker& packer, const int16_t* samples, uint32_t count) {
    std::vector<int16_t> copy(samples, samples + count);
    return packer.add_samples(copy.data(), count);
}

struct Dpcm8Reference {
    std::vector<int16_t> decoded;
    std::vector<soundsinth::codec::dpcm8::Dpcm8Checkpoint> points;
};

// Один проход кодировщика по src теми таблицами, что стоят на страницах
// цепочки: сверяет склейку кусков и страниц, а не выбор таблицы.
inline Dpcm8Reference dpcm8_reference(const soundsinth::memory::PsramStore& psram, uint16_t first_page, const int16_t* src, uint32_t count) {
    namespace dpcm8 = soundsinth::codec::dpcm8;
    Dpcm8Reference ref;
    ref.decoded.resize(count);
    dpcm8::Dpcm8State st{};
    uint16_t page = first_page;
    for (uint32_t from = 0; from < count; from += soundsinth::memory::kPsramPageBytes) {
        const uint32_t n                = std::min(count - from, soundsinth::memory::kPsramPageBytes);
        const uint32_t table            = soundsinth::memory::psram_page_tag(psram, page);
        const dpcm8::Dpcm8State at_page = st;
        std::vector<int8_t> bytes(n);
        dpcm8::Dpcm8Checkpoint points[dpcm8::kBlocksPerPage];
        const uint32_t got = dpcm8::encode_block(src + from, n, from, st, bytes.data(), points, dpcm8::kBlocksPerPage, table);
        ref.points.insert(ref.points.end(), points, points + got);
        dpcm8::decode_block(bytes.data(), n, at_page, ref.decoded.data() + from, table);
        page = soundsinth::memory::psram_page_next(psram, page);
    }
    return ref;
}
