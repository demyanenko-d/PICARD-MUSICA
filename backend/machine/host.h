// SPDX-License-Identifier: MIT
#pragma once

// Хост целиком для точки сборки: связь с машиной на шине, устройства шины,
// звук машины рядом с треком и цикл Core1. Порт знает только эти функции и
// HostDeps; устройства и сеанс - внутри.

#include <cstddef>
#include <cstdint>

#include "machine/protocol/host_protocol.h"
#include "machine/session/session.h"

namespace machine {

// Что знает только порт.
struct HostDeps {
    // Память Beta Disk в банках DivMMC за его кодом (код копирует порт);
    // nullptr - Beta Disk не поднимается.
    uint8_t* bdi_mem       = nullptr;
    size_t bdi_bytes       = 0;
    uint32_t bdi_code_size = 0; // для строки журнала
    // Шаг конфигуратора (Setup Utility) или nullptr.
    ConfigModeServe config_mode = nullptr;
};

// Протокол с машиной и колбэки сеанса - шине порта (hostlink::init).
protocol::HostProtocol& host_protocol();
protocol::HostProtocol::Callbacks host_session_callbacks();

// Настройки (machine::config::settings()) - устройствам хоста.
void host_apply_settings();
// Beta Disk и навигатор берут PSRAM дисководов, до треков. true - взяли.
bool host_reserve_bdi(uint8_t* (*take)(uint32_t bytes));
void host_set_bdi_ext(bool on);

// Core1, после подъёма шины: карты, Z-Controller, Beta Disk, живые чипы,
// General Sound - по настройкам.
void host_init(const HostDeps& d);
// Обслуживание на долгом чтении банка с карты: Z-Controller не ждёт.
void host_bank_service(void* user);
// Core0, до старта цепочки звука: звук машины и живой MIDI с порта AY.
void host_sound_attach();
// Цикл Core1. Не возвращается, но без [[noreturn]]: тогда core1_main уходит
// сюда переходом и освобождает свой кадр - под циклом на стеке Core1 8 Б
// вместо 24. Атрибут вернёт bl и эти 16 Б.
void host_run();

} // namespace machine
