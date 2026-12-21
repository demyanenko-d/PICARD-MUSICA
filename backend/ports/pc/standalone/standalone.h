// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace pc::standalone {

// Кадры вывода - в WAV.
void wav_put(const int16_t* interleaved, uint32_t frames);

} // namespace pc::standalone
