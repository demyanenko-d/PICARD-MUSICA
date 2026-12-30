// SPDX-License-Identifier: MIT
#pragma once

// Общее у звука 2A03 и чипов картриджа NES: огибающая и счётчик длины.

#include <cstdint>

namespace soundsinth::chips {

// Счётчик длины по старшим 5 разрядам регистра периода, в полукадрах.
inline constexpr uint8_t kNesLength[32] = {10, 254, 20, 2,  40, 4,  80, 6,  160, 8,  60, 10, 14, 12, 26, 14,
                                           12, 16,  24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30};

// Огибающая громкости прямоугольника и шума: param (val & 15) - и период
// делителя, и постоянная громкость; loop - ещё и останов счётчика длины.
struct NesEnvelope {
    bool constant = false, loop = false, restart = false;
    int32_t param = 0, div = 0, level = 0;
    void load(uint8_t data) {
        param    = data & 15;
        constant = ((data >> 4) & 1) != 0;
        loop     = ((data >> 5) & 1) != 0;
    }
    // Такт четверти кадра: перезапуск после записи длины, иначе делитель.
    void clock() {
        if (restart) {
            restart = false;
            level   = 15;
            div     = 0;
        } else if (++div > param) {
            div = 0;
            if (loop && level == 0) {
                level = 15;
            } else if (level > 0) {
                --level;
            }
        }
    }
    int32_t volume() const { return constant ? param : level; }
};

} // namespace soundsinth::chips
