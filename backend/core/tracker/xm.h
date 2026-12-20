// SPDX-License-Identifier: MIT
#pragma once

// Загрузчик XM: огибающие, keymap, relative_note, дельта-кодированные
// сэмплы (не сжатие, но декодирование последовательное, с накоплением).
//
// Только раскладка версии >= 0x0104 (почти все реальные файлы). Старые
// 1.02/1.03 (8-байтный заголовок паттерна, инструменты до паттернов)
// отклоняются с ошибкой.

#include <cstdint>

#include "core/model/song.h"
#include "core/io/byte_source.h"
#include "core/memory/track_memory.h"

namespace soundsinth::tracker::xm {

// false - out непригоден, mem сбросить перед следующей попыткой; reason_out -
// причина. metadata_only - без PCM: сэмплы тянет tracker::load_sample_pcm() по одному.
bool load(io::ByteSource src, memory::TrackMemory& mem, model::Song& out, const char** reason_out = nullptr, bool metadata_only = false);

} // namespace soundsinth::tracker::xm
