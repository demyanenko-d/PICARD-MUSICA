// SPDX-License-Identifier: MIT
// Общее у файлов сеанса хоста: цикл, журнал.
#pragma once

#include <cstdint>

#include "platform/compiler.h"
#include "util/single_writer.h"

#include "core/sample_rate.h"

#include "machine/core1_diag.h"
#include "machine/session/session.h"

namespace machine {

// Выходные отсчёты -> минуты (по модулю 100) и секунды.
struct MinSec {
    uint8_t minutes;
    uint8_t seconds;
};
inline MinSec to_min_sec(uint32_t frames) {
    const uint32_t total_seconds = frames / soundsinth::kSampleRateHz;
    return {static_cast<uint8_t>((total_seconds / 60u) % 100u), static_cast<uint8_t>(total_seconds % 60u)};
}

// Оборот цикла Core1 или его ожидания: по g_core1_loops журнал Core0
// отличает занятый Core1 от стоящего.
SOUNDSINTH_ALWAYS_INLINE void count_core1_loop() {
    util::single_writer_add(g_core1_loops, 1u);
}

// Шаг цикла Core1 для журнала: на каком шаге он стоит.
SOUNDSINTH_ALWAYS_INLINE void mark_core1_step(Core1Step s) {
    g_core1_step.store(s, std::memory_order_relaxed);
}

// Обслуживание карты и шины, пока загрузка ждёт данных от хоста. user -
// SessionOrchestrator.
//
// Карта обслуживается первой и во всех сборках: на машине без своего
// интерфейса хост читает файл с нашей карты, и без обслуживания выходит
// круговое ожидание - Z80 ждёт сектор, плата ждёт Z80.
void serve_and_wait(void* user);

// Новая сессия хоста: прошлый трек снят, источник на шине и запрос плееру
// готовы. Между ними цикл зовёт player::track_load - под загрузкой нет
// кадра сеанса.
void prepare_session(SessionOrchestrator& orch);
// Итог загрузки - хосту. true - трек играет.
bool finish_session(SessionOrchestrator& orch, player::LoadOutcome outcome);

// --- Журнал сеанса ---

void log_session_link(const protocol::HostProtocol::Counters& c, const char* when);
void log_host_presence(bool here);
// Счётчики протокола за сессию - в отчёт об отказе загрузки.
void log_failure_counters(const protocol::HostProtocol::Counters& c);

} // namespace machine
