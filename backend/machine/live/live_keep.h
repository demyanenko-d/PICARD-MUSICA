// SPDX-License-Identifier: MIT
#pragma once

// Память живых чипов: начало арены трека, переживает смену трека
// (arena_keep).

#include <cstdint>

#include "platform/log.h"

#include "core/memory/arena.h"

namespace machine::live {

// Место под n объектов T в начале арены; nullptr - места нет, чип what
// выключен (строка журнала).
template <typename T>
T* keep_units(soundsinth::memory::Arena& arena, uint32_t n, const char* what) {
    void* const p = soundsinth::memory::arena_keep(arena, n * sizeof(T), alignof(T));
    if (p == nullptr) platform::debug_logf("%s: no room at the start of the track arena, the live chip is off\n", what);
    return static_cast<T*>(p);
}

} // namespace machine::live
