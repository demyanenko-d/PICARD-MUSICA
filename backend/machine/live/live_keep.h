// SPDX-License-Identifier: MIT
#pragma once

// Память живых чипов: начало арены трека, переживает смену трека
// (arena_keep).

#include <cstdint>

#include "platform/log.h"

#include "core/memory/arena.h"
#include "core/memory/track_memory.h"

namespace machine::live {

// Доли живых чипов в soundsinth::memory::kLiveKeepBytes: AY и TurboSound
// (с FM-частью), SAA, Covox и Soundrive. Каждое место keep сверяет свою.
inline constexpr uint32_t kKeepAyBytes  = 9472;
inline constexpr uint32_t kKeepSaaBytes = 6656;
inline constexpr uint32_t kKeepDacBytes = 2304;
static_assert(kKeepAyBytes + kKeepSaaBytes + kKeepDacBytes <= soundsinth::memory::kLiveKeepBytes, "the live chips fit their share of the track arena");

// Место под n объектов T в начале арены; nullptr - места нет, чип what
// выключен (строка журнала).
template <typename T>
T* keep_units(soundsinth::memory::Arena& arena, uint32_t n, const char* what) {
    void* const p = soundsinth::memory::arena_keep(arena, n * sizeof(T), alignof(T));
    if (p == nullptr) platform::debug_logf("%s: no room at the start of the track arena, the live chip is off\n", what);
    return static_cast<T*>(p);
}

} // namespace machine::live
