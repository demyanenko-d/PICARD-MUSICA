// SPDX-License-Identifier: MIT
#pragma once

// Модули трекеров под AdLib (OPL2, OPL3) - в журнал VGM: начало при загрузке,
// остальное шагами Conversion по ходу игры.

#include <cstdint>

#include "util/service.h"
#include "core/chiptune/chiptune_track.h"

namespace soundsinth::chiptune {

// d - начало файла, avail байт из size.
bool opl_sniff(const uint8_t* d, uint32_t avail, uint32_t size);
// file - во временной зоне PSRAM; остальное - как у load_track_start.
bool load_opl(const uint8_t* file, uint32_t len, memory::TrackMemory& mem, uint8_t layout, Track& out, const char** error, util::ServiceFn service, void* user);

} // namespace soundsinth::chiptune
