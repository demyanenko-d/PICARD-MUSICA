// SPDX-License-Identifier: MIT
#pragma once

// Жив ли Core1 - для журнала и сторожа: обороты основного цикла и
// обслуживания без ожидания, фаза и шаг витка. Пишет только основной поток
// Core1 (сеанс, разбор модуля GS), читает порт.
//
// Стоящий счётчик с фазой называет место, где Core1 ждёт: окно от хоста
// (Load), снос движка на Core0 (TeardownWait), разбор модуля GS без
// обслуживания шины.

#include <atomic>
#include <cstdint>

namespace machine {

enum class Core1Phase : uint8_t { Loop, Load, TeardownWait, GsModule };
extern std::atomic<uint32_t> g_core1_loops;
extern std::atomic<Core1Phase> g_core1_phase;

// Шаг цикла Core1 при фазе Loop: на каком вызове стоит цикл.
enum class Core1Step : uint8_t {
    GsPoll,
    Watch,
    HostService,
    SdTask,
    UsbTask,
    Transport,
    LiveServe,
    PlanLoad,
    IdleWait,
    RunSession,
};
extern std::atomic<Core1Step> g_core1_step;

// Имена фазы и шага для журнала - одни на все строки.
inline const char* core1_phase_name(Core1Phase phase) {
    switch (phase) {
        case Core1Phase::Loop:
            return "loop";
        case Core1Phase::Load:
            return "load";
        case Core1Phase::TeardownWait:
            return "engine teardown";
        case Core1Phase::GsModule:
            return "GS module";
    }
    return "?";
}

inline const char* core1_step_name(Core1Step step) {
    switch (step) {
        case Core1Step::GsPoll:
            return "gs";
        case Core1Step::Watch:
            return "watchdogs";
        case Core1Step::HostService:
            return "host";
        case Core1Step::SdTask:
            return "card";
        case Core1Step::UsbTask:
            return "usb";
        case Core1Step::Transport:
            return "remote";
        case Core1Step::LiveServe:
            return "live";
        case Core1Step::PlanLoad:
            return "plan";
        case Core1Step::IdleWait:
            return "wait";
        case Core1Step::RunSession:
            return "session";
    }
    return "?";
}

} // namespace machine
