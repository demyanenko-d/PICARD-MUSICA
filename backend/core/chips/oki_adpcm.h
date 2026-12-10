// SPDX-License-Identifier: MIT
#pragma once

// ADPCM OKI (MSM6295, MSM6258): разность по шагу 0-48 и полубайту.

#include <cstdint>

namespace soundsinth::chips {

inline constexpr uint32_t kOkiDiffs = 49 * 16;

// diff[step * 16 + nib] - разность полубайта nib на шаге step.
void oki_diff_table(int16_t* diff);

} // namespace soundsinth::chips
