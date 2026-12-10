// SPDX-License-Identifier: MIT
#pragma once

// Трек без движка и секвенсора: источник шины сам считает звук - журнал VGM,
// поток MP3. Объект - в арене трека, живёт до смены трека. Функции зовёт
// задача цепочки звука на Core0.

#include <cstdint>

namespace soundsinth::audio {

// Итог трека на сносе.
struct StreamEnd {
    uint32_t frames;    // отыграно кадров
    bool ended;         // источник кончился сам
    uint32_t core_pct;  // доля ядра на рендер за трек
    uint32_t underruns; // андерраны вывода за трек
};

struct StreamTrack {
    void* self = nullptr;
    // Прибавить n кадров к сумме шины (Q24.8). false - источник кончился.
    bool (*render_add)(void* self, int32_t* mix_l, int32_t* mix_r, uint32_t n) = nullptr;
    // Перемотка вперёд на n кадров; сколько пройдено на самом деле.
    uint32_t (*skip)(void* self, uint32_t n) = nullptr;
    // Голосов слышно сейчас - для телеметрии.
    uint32_t (*heard)(const void* self) = nullptr;
    // Кадров, отыгранных тишиной без данных, с начала трека; nullptr - не
    // бывает. Позиция трека их не считает.
    uint32_t (*starved)(const void* self) = nullptr;
    // Строка итога в журнал.
    void (*log_end)(const void* self, const StreamEnd& end) = nullptr;
};

} // namespace soundsinth::audio
