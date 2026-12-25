// SPDX-License-Identifier: MIT
#include "machine/events.h"

#include "machine/core1_diag.h"

namespace machine {

std::atomic<uint32_t> g_host_gone{0};
std::atomic<uint32_t> g_music_stop_req{0};
std::atomic<uint32_t> g_gs_reset_req{0};
std::atomic<bool> g_stop_by_program{false};

// Наблюдение за циклом Core1 (core1_diag.h): пишет Core1, читает журнал Core0.
std::atomic<uint32_t> g_core1_loops{0};
std::atomic<Core1Step> g_core1_step{Core1Step::GsPoll};
std::atomic<Core1Phase> g_core1_phase{Core1Phase::Loop};

} // namespace machine
