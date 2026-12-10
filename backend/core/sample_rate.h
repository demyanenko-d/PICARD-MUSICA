// SPDX-License-Identifier: MIT
#pragma once

// Частота выхода звука. Общая для движков, живых чипов и шины: не
// настройка для -D, под неё подобраны длины линий ревербератора.

#include <cstdint>

namespace soundsinth {

// Частота выхода, отсчётов в секунду.
inline constexpr uint32_t kSampleRateHz = 44100;

} // namespace soundsinth
