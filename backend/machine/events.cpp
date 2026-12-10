// SPDX-License-Identifier: MIT
#include "machine/events.h"

namespace machine {

std::atomic<uint32_t> g_machine_resets{0};
std::atomic<uint32_t> g_music_stop_req{0};
std::atomic<uint32_t> g_gs_reset_req{0};

} // namespace machine
