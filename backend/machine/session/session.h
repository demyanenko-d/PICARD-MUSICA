// SPDX-License-Identifier: MIT
#pragma once

// Сеанс трека на Core1, единственный владелец Callbacks у HostProtocol: по START
// грузит трек (разбор без PCM, план, префетч первых позиций), стартует звук и
// догружает хвост плана фоном; позиция хосту раз в секунду, в конце - Ended.
// Сэмпл, до которого догрузка не дошла, молчит.
// on_session_start только взводит флаг: загрузка сама крутит poll().

#include <cstdint>

#include "player/load/progressive_loader.h"
#include "player/load/sample_prefetch.h"
#include "player/load/session_loader.h"

#include "machine/protocol/bus_byte_source.h"
#include "machine/protocol/host_protocol.h"

namespace soundsinth::mp3 {
struct Track;
}
namespace soundsinth::vgm {
class Player;
struct Loading;
} // namespace soundsinth::vgm

namespace machine {

struct SessionOrchestrator {
    explicit SessionOrchestrator(protocol::HostProtocol& p) : protocol(p) {}

    protocol::HostProtocol& protocol;

    // Пишут колбэки протокола (on_session_start, on_reset) изнутри
    // HostProtocol::poll(), а его крутит каждое ожидание загрузки: поля
    // меняются посреди run_session_load и шага догрузки. Читать заново при
    // каждой проверке, в локальные не копировать.
    bool session_pending = false;
    bool reset_by_host   = false; // RESET хоста после начала сессии
    bool playing         = false; // трек загружен и мог начать играть (звать ли set_position)
    bool background_load = false; // идёт шаг догрузки плана: позицию хосту шлёт и ожидание данных

    uint32_t pending_file_length = 0;
    // Стратегию обхода файла выбирает хост (параметр команды начала
    // сессии): Wild Commander платит за прыжок назад перечитыванием файла с
    // начала, TR-DOS переходит на любое место без перечитывания.
    player::load::LoadOrder pending_load_order = player::load::LoadOrder::ByFile;
    // Не null, пока жива сессия, а не только пока разбираются метаданные:
    // фоновая догрузка тянет данные уже после старта звука тем же
    // источником. on_reset передаётся сюда.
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

    // Состояние трека: close_session_source снимает его целиком.
    struct Track {
        // Кадров затухания перед концом трека.
        uint32_t end_fade = 0;
        // Самый долгий шаг фоновой догрузки и его сэмпл - в строку конца
        // плана.
        uint32_t longest_step_us     = 0;
        uint16_t longest_step_sample = 0;
        // Ended хосту уже выставлен; кадр позиции уходит хосту по
        // изменению, повторять set_position() не нужно.
        bool ended_notified = false;
        // Последний шаг повторного прохода по плану (мкс): проход идёт не
        // чаще kRescanIntervalUs.
        uint32_t last_rescan_us = 0;
        // Итог фазы A: формат, длительность прохода (по ней виден конец
        // трека), причины отказа каждого загрузчика - для отчёта о провале.
        // В объекте, а не на стеке Core1.
        player::load::SessionLoadResult load_result;
        // План и состояние фоновой догрузки.
        player::load::ProgressiveLoader plan;
        // Поток MP3 трека: его кольцо пополняет цикл. nullptr - трек не MP3.
        soundsinth::mp3::Track* mp3 = nullptr;
        // Журнал VGM, который дочитывает цикл; nullptr - загружен весь или
        // трек не VGM.
        soundsinth::vgm::Loading* vgm_loading = nullptr;
        soundsinth::vgm::Player* vgm          = nullptr;

        // Поток трека (MP3, журнал VGM) дочитывается циклом.
        bool needs_feed() const { return mp3 != nullptr || vgm_loading != nullptr; }
    } track;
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
