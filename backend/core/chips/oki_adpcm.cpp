// SPDX-License-Identifier: MIT
#include "core/chips/oki_adpcm.h"

#include <cmath>

namespace soundsinth::chips {

void oki_diff_table(int16_t (&diff)[kOkiDiffs]) {
    static constexpr int8_t kBits[16][4] = {{1, 0, 0, 0},  {1, 0, 0, 1},  {1, 0, 1, 0},  {1, 0, 1, 1},  {1, 1, 0, 0},  {1, 1, 0, 1},
                                            {1, 1, 1, 0},  {1, 1, 1, 1},  {-1, 0, 0, 0}, {-1, 0, 0, 1}, {-1, 0, 1, 0}, {-1, 0, 1, 1},
                                            {-1, 1, 0, 0}, {-1, 1, 0, 1}, {-1, 1, 1, 0}, {-1, 1, 1, 1}};
    for (int32_t step = 0; step <= 48; step++) {
        const int32_t v = static_cast<int32_t>(std::floor(16.0 * std::pow(11.0 / 10.0, step)));
        for (int32_t nib = 0; nib < 16; nib++) {
            diff[step * 16 + nib] = static_cast<int16_t>(kBits[nib][0] * (v * kBits[nib][1] + v / 2 * kBits[nib][2] + v / 4 * kBits[nib][3] + v / 8));
        }
    }
}

} // namespace soundsinth::chips
