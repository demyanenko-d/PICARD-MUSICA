// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

#if defined(__ARM_FEATURE_DSP)
#include <arm_acle.h>
#include <cstring>
#endif

namespace util {

// sum + a[0] * b[0] + a[1] * b[1].
inline int32_t dual_mac(int32_t sum, const int16_t* a, const int16_t* b) {
#if defined(__ARM_FEATURE_DSP)
    int16x2_t x, y;
    std::memcpy(&x, a, sizeof(x));
    std::memcpy(&y, b, sizeof(y));
    return __smlad(x, y, sum);
#else
    return sum + a[0] * b[0] + a[1] * b[1];
#endif
}

// sum + a[0] * b[1] + a[1] * b[0].
inline int32_t dual_mac_cross(int32_t sum, const int16_t* a, const int16_t* b) {
#if defined(__ARM_FEATURE_DSP)
    int16x2_t x, y;
    std::memcpy(&x, a, sizeof(x));
    std::memcpy(&y, b, sizeof(y));
    return __smladx(x, y, sum);
#else
    return sum + a[0] * b[1] + a[1] * b[0];
#endif
}

} // namespace util
