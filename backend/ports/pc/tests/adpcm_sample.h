// SPDX-License-Identifier: MIT
#pragma once

// Сэмпл в ModPlug-ADPCM для тестов загрузчиков: 10, -10, 20, -20, 30.

#include <cstdint>

#include "core/memory/track_memory.h"
#include "testing.h"

inline constexpr uint8_t kAdpcmBody[] = {0, 10, 0xec, 30, 0xd8, 50, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x21, 0x43, 0x05};

inline void check_adpcm_sample(soundsinth::memory::TrackMemory& mem, uint16_t index) {
    const soundsinth::memory::SampleCacheEntry* e = soundsinth::memory::sample_cache_find(mem.sample_cache, index);
    CHECK(e != nullptr);
    if (e == nullptr) return;
    const auto* p        = reinterpret_cast<const int8_t*>(soundsinth::memory::psram_page_ptr(mem.psram, e->first_page));
    const int8_t want[5] = {10, -10, 20, -20, 30};
    for (int i = 0; i < 5; ++i)
        CHECK_EQ(p[i], want[i]);
}
