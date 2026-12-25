// SPDX-License-Identifier: MIT
#pragma once

// Раздел TOOLS конфигуратора, сторона Core1: все экраны, кроме терминала
// Wi-Fi. Карта и флешка живут на Core1.

#include <cstdint>

#include "core/memory/track_memory.h"

namespace setup::tools {

// Утилиты и их буферы: временный буфер арены при первом экране TOOLS,
// вплотную к sizeof; входит в сумму блоков конфигуратора.
inline constexpr uint32_t kToolMemBytes = 10368;

// Обслужить экран инструмента. Зовётся из цикла Core1 на каждом обороте,
// только в режиме конфигуратора; долгая работа идёт шагами.
void tools_serve(uint8_t* page, soundsinth::memory::TrackScratch& scratch);

} // namespace setup::tools