// SPDX-License-Identifier: MIT
// Сторожа на Core1: стоящий Core0 и трек, у которого не растёт позиция.
// Строка на застой и строка на возобновление.
#pragma once

#include <cstdint>

namespace machine {

struct SessionOrchestrator;

// Core0 не крутит app_task.
void watch_core0(uint32_t now);
// Трек играет, а отыгранное не растёт.
void watch_playback(const SessionOrchestrator& orch, uint32_t now);

} // namespace machine
