// SPDX-License-Identifier: MIT
#pragma once

// Сэмпл, который звучит, пока грузится: страницы заняты сразу все и полны
// тишины, сэмпл уже в каталоге, PCM дописывается кусками. Между кусками
// можно грузить другие сэмплы.

#include <cstdint>
#include <optional>

#include "core/codec/sample_pack.h"
#include "core/io/byte_source.h"
#include "core/model/song.h"
#include "core/tracker/pack_file_pcm.h"

namespace soundsinth::tracker {

struct SampleStream {
    uint16_t sample_index = 0;
    uint32_t file_pos     = 0; // откуда читать следующий кусок
    PcmCursor cursor;
    std::optional<codec::SamplePacker> packer; // пусто - поток свободен

    bool active() const { return packer.has_value(); }
};

// Занять страницы и опубликовать тишину. false - сэмпл не опубликован,
// причина в reason_out (как у load_sample_pcm), поток свободен.
bool stream_open(SampleStream& s, memory::TrackMemory& mem, const model::Song& song, uint16_t sample_index, const char** reason_out);

// Следующий кусок: до 4096 отсчётов, у сжатого IT - блок. Загружен весь -
// поток свободен. false - сбой, поток свободен, недогруженное остаётся
// тишиной.
bool stream_step(SampleStream& s, io::ByteSource src, memory::TrackMemory& mem, const model::Song& song, const char** reason_out);

} // namespace soundsinth::tracker
