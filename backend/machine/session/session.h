// SPDX-License-Identifier: MIT
#pragma once

// Сеанс хоста на Core1, единственный владелец Callbacks у HostProtocol: по
// START открывает трек в плеере с источником на шине (player/player.h) и
// отвечает хосту - метаданные, ход загрузки, позиция раз в секунду,
// индикаторы, в конце - Ended. Цикл Core1 обслуживает устройства шины и
// делает шаг плеера.
// on_session_start только взводит флаг: загрузка сама крутит poll().

#include <cstdint>

#include "player/load/session_loader.h"
#include "player/player.h"

#include "machine/protocol/bus_byte_source.h"
#include "machine/protocol/host_protocol.h"

namespace machine {

struct SessionOrchestrator {
    explicit SessionOrchestrator(protocol::HostProtocol& p) : protocol(p) {}
    protocol::HostProtocol& protocol;
    // Пишут колбэки протокола (on_session_start, on_reset) изнутри
    // HostProtocol::poll(), а его крутит каждое ожидание загрузки: поля
    // меняются посреди загрузки и шага догрузки. Читать заново при каждой
    // проверке, в локальные не копировать.
    bool session_pending         = false;
    bool reset_by_host           = false; // RESET хоста после начала сессии
    bool background_load         = false; // идёт шаг догрузки плана: позицию хосту шлёт и ожидание данных
    uint32_t pending_file_length = 0;
    uint32_t pending_gone_seen   = 0; // g_host_gone на START
    // Стратегию обхода файла выбирает хост (параметр команды начала
    // сессии): Wild Commander платит за прыжок назад перечитыванием файла с
    // начала, TR-DOS переходит на любое место без перечитывания.
    player::load::LoadOrder pending_load_order = player::load::LoadOrder::ByFile;
    // Источник трека на шине: живёт, пока плеер может читать файл. on_reset
    // передаётся сюда.
    protocol::BusByteSource* current_bus_source = nullptr;
    alignas(protocol::BusByteSource) uint8_t bus_source_storage[sizeof(protocol::BusByteSource)];
    bool host_here = true; // клиент хоста опрашивает порт состояния (для строки лога)
    // Виды телеметрии, заказанные хостом в начале сеанса (kTelemetry*).
    uint8_t telemetry = 0;
    // Итог связи этой сессии уже в журнале (конец плана или отказ); нет -
    // его печатает старт следующей сессии. До первой сессии печатать нечего.
    bool link_reported = true;
    // Когда хосту ушла позиция (мкс) и номер метров Core0, отданных
    // последними (player::state::g_meter_seq).
    uint32_t last_position_us = 0;
    uint32_t meter_seq        = 0;
    // Запрос трека плееру - здесь, а не на стеке Core1: под загрузкой лежит
    // самый глубокий путь стека. В конце: поля витка - с короткими смещениями.
    player::TrackRequest request;
    uint32_t teardown_wait_ms = 0; // сколько загрузка ждала сноса движка
};

// Колбэки протокола: их ставит порт, когда поднимает связь.
protocol::HostProtocol::Callbacks session_orchestrator_callbacks(SessionOrchestrator& orch);

[[noreturn]] void session_orchestrator_run(SessionOrchestrator& orch);

// Виток режима конфигуратора: его ставит прошивка до session_orchestrator_run,
// плееру сам конфигуратор не известен. page - страница обмена с ПЗУ.
using ConfigModeServe = void (*)(protocol::HostProtocol& host, uint8_t* page);
void session_set_config_mode(ConfigModeServe serve);

// Обслужить карту и протокол и вернуться. Для долгих работ Core1, где
// ждать нечего (распаковка сэмпла банка, снос движка перед разбором
// модуля GS): __wfi усыпил бы Core1 до следующего обращения хоста.
void serve_without_wait(void* user);

} // namespace machine
