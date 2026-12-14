// SPDX-License-Identifier: MIT
// Общее у файлов сеанса: цикл, загрузка трека, журнал.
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

// Прогресс загрузки сэмплов хосту (kStPsramStats): всего, в очереди, загружено.
inline void publish_load_progress(SessionOrchestrator& orch) {
    const uint16_t left = static_cast<uint16_t>(orch.track.plan.plan_count - orch.track.plan.plan_next);
    orch.protocol.set_psram_stats(orch.track.plan.plan_count, left, orch.track.plan.plan_next);
}

// --- Цикл сеанса ---

// Обслуживание карты и шины, пока загрузка ждёт данных от хоста. user -
// SessionOrchestrator.
//
// Карта обслуживается первой и во всех сборках: на машине без своего
// интерфейса хост читает файл с нашей карты, и без обслуживания выходит
// круговое ожидание - Z80 ждёт сектор, плата ждёт Z80.
void serve_and_wait(void* user);
// Шаг фоновой догрузки (логика в ядре). false - ждать позицию, план кончился
// или источник закрыт: на false выходит цикл префетча.
// prefetch - фаза C, звука ещё нет: вытеснения нет никогда. Кадры
// g_playback_frames в это время - прошлого трека (обнуляет их публикация
// нового), и запрет по ним зависел бы от длины предыдущей песни.
bool load_next_planned_sample(SessionOrchestrator& orch, bool prefetch = false);

// --- Загрузка трека ---

// Снять источник и состояние трека: фоновая догрузка встаёт до сброса памяти
// трека, иначе сброс разрушит то, во что она пишет. Разовая - во флеше.
void close_session_source(SessionOrchestrator& orch);
// Новая сессия хоста: снос прошлого трека, фазы A-D, хвост - фоном. true -
// трек играет.
bool run_session(SessionOrchestrator& orch);

// --- Журнал сеанса ---

// Отчёт об отказе загрузки: целиком со счётчиками, одним куском. Звать с
// верхнего уровня цикла, где загрузка уже вернулась, - не из
// загрузчика и не из serve_without_wait.
void report_load_failure(SessionOrchestrator& orch);
// Отказ загрузки сэмпла по плану.
void log_load_failure(const SessionOrchestrator& orch, uint16_t idx, const char* reason);
void log_tracker_load_stats();
// Отказы загрузки без плана (сэмплов больше kProgressiveSamplesMax): одна
// строка после цикла - первый отказ и сколько всего. Строка на каждый отказ
// переполнила бы кольцо лога: сэмплов там сотни.
struct UnplannedFailures {
    uint32_t count           = 0;
    uint16_t first           = 0;
    const char* first_reason = nullptr;
};
void log_unplanned_failures(const UnplannedFailures& f, uint16_t total);
void log_evictions(const SessionOrchestrator& orch, uint16_t pos);
void log_session_link(const protocol::HostProtocol::Counters& c, const char* when);
// План кончился: итог связи и догрузки.
void finish_plan(SessionOrchestrator& orch);
void log_host_presence(bool here);
void log_duration(const SessionOrchestrator& orch, uint32_t phase_a_ms);
void log_midi_stats();
// Время до первой ноты по частям (снос движка, план, префетч) и отказы префетча - в журнал.
struct PrefetchReport {
    uint16_t samples;
    uint16_t positions;
    uint32_t prefetch_ms;
    uint16_t failed;
    uint32_t teardown_ms;
    uint32_t plan_ms;
};
void log_prefetch(const SessionOrchestrator& orch, const PrefetchReport& r);

} // namespace machine
