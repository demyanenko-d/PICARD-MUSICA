// SPDX-License-Identifier: MIT
#pragma once

// Загрузчик MOD: io::ByteSource -> резидентные метаданные Song ->
// сжатые паттерны в PSRAM (PatternPacker) -> сэмплы в Raw8-страницах
// PSRAM (SamplePacker; MOD-сэмплы всегда 8 бит).

#include <cstdint>

#include "core/model/song.h"
#include "core/io/byte_source.h"
#include "core/memory/track_memory.h"

namespace soundsinth::tracker::mod {

// false - out непригоден, mem сбросить перед следующей попыткой; reason_out -
// причина. metadata_only - без PCM: сэмплы тянет tracker::load_sample_pcm() по одному.
bool load(io::ByteSource src, memory::TrackMemory& mem, model::Song& out, const char** reason_out = nullptr, bool metadata_only = false);

} // namespace soundsinth::tracker::mod
