// SPDX-License-Identifier: MIT
#pragma once

// Загрузчик MOD: io::ByteSource -> резидентные метаданные Song ->
// сжатые паттерны в PSRAM (PatternPacker) -> сэмплы в Raw8-страницах
// PSRAM (SamplePacker; MOD-сэмплы всегда 8 бит).

#include "core/model/song.h"
#include "core/io/byte_source.h"
#include "core/memory/track_memory.h"

namespace soundsinth::tracker::mod {

// false - out непригоден, mem сбросить перед следующей попыткой; error_out -
// причина. metadata_only - без PCM: сэмплы тянет load_sample_pcm() по одному.
bool load(io::ByteSource src, memory::TrackMemory& mem, soundsinth::model::Song& out, const char** error_out = nullptr, bool metadata_only = false);

// Распаковать PCM одного сэмпла в PSRAM и опубликовать в каталоге. Повторный
// вызов займёт вторую цепочку страниц; false - сэмпл остался нерезидентным,
// трек играет дальше.
bool load_sample_pcm(io::ByteSource src, memory::TrackMemory& mem, const soundsinth::model::Song& song, uint16_t sample_index,
                     const char** reason_out = nullptr);
} // namespace soundsinth::tracker::mod
