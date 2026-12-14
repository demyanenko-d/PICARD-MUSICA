// SPDX-License-Identifier: MIT
#pragma once

// ADPCM OKI (MSM6295, MSM6258): разность по шагу 0-48 и полубайту.

#include <cstdint>

#include "util/saturate.h"

namespace soundsinth::chips {

inline constexpr uint32_t kOkiDiffs = 49 * 16;

// diff[step * 16 + nib] - разность полубайта nib на шаге step.
void oki_diff_table(int16_t (&diff)[kOkiDiffs]);

// Сдвиг шага по младшим трём разрядам полубайта.
inline constexpr int32_t kOkiIndexShift[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

// Следующий шаг 0-48 после полубайта nib.
inline int32_t oki_step(int32_t step, uint32_t nib) {
    step += kOkiIndexShift[nib & 7u];
    return util::clamp_i32(step, 0, 48);
}

} // namespace soundsinth::chips
