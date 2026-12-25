// SPDX-License-Identifier: MIT
#pragma once

// События машины для цикла Core1: сброс машины, остановка музыки, сброс
// карты GS. Пишет порт (сигналы машины, клавиатура) функциями ниже, читает
// машина (сеанс, байты с шины).

#include <atomic>
#include <cstdint>

#include "util/single_writer.h"
namespace machine {

// Сколько раз программа хоста исчезла: сброс машины или запуск программы из
// навигатора, при любой настройке. Ожидание окна загрузки по нему
// обрывается: кадра RESET не будет.
extern std::atomic<uint32_t> g_host_gone;

inline void note_host_gone() {
    util::single_writer_add(g_host_gone, 1u);
}

// Остановить музыку, играющую без хоста: сброс машины или запуск программы
// из навигатора (по настройке STOP_MUSIC_ON_RESET), F10. Счётчик просьб;
// цикл Core1 исполняет их так же, как сброс от хоста. g_gs_reset_req - то
// же со сбросом карты GS: всё, кроме F10. g_stop_by_program - последний
// сброс GS просил запуск программы, для строки журнала.
enum class MusicStop : uint8_t { F10, MachineReset, ProgramStart };
extern std::atomic<uint32_t> g_music_stop_req;
extern std::atomic<uint32_t> g_gs_reset_req;
extern std::atomic<bool> g_stop_by_program;

inline void music_stop_request(MusicStop why) {
    if (why != MusicStop::F10) {
        g_stop_by_program.store(why == MusicStop::ProgramStart, std::memory_order_relaxed);
        g_gs_reset_req.fetch_add(1, std::memory_order_relaxed);
    }
    g_music_stop_req.fetch_add(1, std::memory_order_release);
}

} // namespace machine
