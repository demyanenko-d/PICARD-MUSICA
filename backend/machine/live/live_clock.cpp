// SPDX-License-Identifier: MIT
#include "machine/live/live_clock.h"

namespace machine::live {

int32_t g_live_out_skew_q32 = 0;

void live_clock_set_out_rate(uint64_t actual_millihz, uint32_t nominal_hz) {
    const uint64_t nominal_millihz = static_cast<uint64_t>(nominal_hz) * 1000u;
    if (nominal_millihz == 0) return;
    g_live_out_skew_q32 = static_cast<int32_t>(static_cast<int64_t>((actual_millihz << 32) / nominal_millihz) - (int64_t{1} << 32));
}

} // namespace machine::live
