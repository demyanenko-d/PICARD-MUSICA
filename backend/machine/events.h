// SPDX-License-Identifier: MIT
#pragma once

// События машины для цикла Core1: сброс машины, остановка музыки, сброс
// карты GS. Пишет порт (сигналы машины, клавиатура) функциями ниже, читает
// машина (сеанс, байты с шины).

#include <atomic>
#include <cstdint>

namespace machine {

// Сбросов машины с загрузки, при любой настройке. Ожидание окна загрузки
// по нему обрывается: программа хоста исчезла, кадра RESET не будет.
extern std::atomic<uint32_t> g_machine_resets;

inline void note_machine_reset() {
    g_machine_resets.store(g_machine_resets.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
}

// Остановить музыку, играющую без хоста: сброс машины (по настройке
// STOP_MUSIC_ON_RESET) или F10. Счётчик просьб; цикл Core1 исполняет их
// так же, как сброс от хоста. g_gs_reset_req - то же со сбросом карты GS:
// только сброс машины.
extern std::atomic<uint32_t> g_music_stop_req;
extern std::atomic<uint32_t> g_gs_reset_req;

inline void music_stop_request(bool gs_reset) {
    if (gs_reset) g_gs_reset_req.fetch_add(1, std::memory_order_relaxed);
    g_music_stop_req.fetch_add(1, std::memory_order_release);
}

} // namespace machine
