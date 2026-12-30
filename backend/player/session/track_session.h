// SPDX-License-Identifier: MIT
// Сеанс трека, внутреннее у файлов player/session: состояние, загрузка
// потоков, журнал. Клиенты видят только player/player.h.
#pragma once

#include <cstdint>

#include "core/audio/stream_track.h"

#include "player/load/progressive_loader.h"
#include "player/load/sample_prefetch.h"
#include "player/load/session_loader.h"
#include "player/player.h"

namespace soundsinth::vgm {
struct Loading;
}
namespace soundsinth::chiptune {
struct Conversion;
}

namespace player::session {

// Состояние трека: track_close снимает его целиком.
struct Track {
    // Кадров затухания перед концом трека.
    uint32_t end_fade = 0;
    // Самый долгий шаг фоновой догрузки и его сэмпл - в строку конца
    // плана.
    uint32_t longest_step_us     = 0;
    uint16_t longest_step_sample = 0;
    // Конец клиенту уже сообщён; позиция дальше не нужна.
    bool ended_notified = false;
    // Последний шаг повторного прохода по плану (мкс): проход идёт не
    // чаще kRescanIntervalUs.
    uint32_t last_rescan_us = 0;
    // Итог фазы A: формат, длительность прохода (по ней виден конец
    // трека), причины отказа каждого загрузчика - для отчёта о провале.
    // В объекте, а не на стеке.
    load::SessionLoadResult load_result;
    // План и состояние фоновой догрузки.
    load::ProgressiveLoader plan;
    // Большие сэмплы, которые звучат, пока грузятся.
    load::SampleStreams streams;
    // Итог плана уже в журнале.
    bool plan_reported = false;
    // Поток MP3 трека: его кольцо пополняет фоновый шаг. nullptr - трек не MP3.
    soundsinth::mp3::Track* mp3 = nullptr;
    // Журнал VGM, который дочитывает фоновый шаг; nullptr - загружен весь
    // или трек не VGM.
    soundsinth::vgm::Loading* vgm_loading = nullptr;
    soundsinth::vgm::Player* vgm          = nullptr;
    // Модуль чипа, чей журнал дописывает фоновый шаг; nullptr - журнал весь.
    soundsinth::chiptune::Conversion* conversion = nullptr;
    // Конец его прошлого шага и отдых после него, мкс.
    uint32_t convert_ended_us = 0, convert_rest_us = 0;

    // Поток трека (MP3, журнал) пополняется фоновым шагом.
    bool needs_feed() const { return mp3 != nullptr || vgm_loading != nullptr || conversion != nullptr; }
};

struct State {
    // Запрос клиента: живёт у него, пока трек открыт.
    const TrackRequest* req = nullptr;
    // Источник трека открыт: track_load взял его, track_close снимает.
    bool open = false;
    // track_abort после начала загрузки. Ставится изнутри ожиданий:
    // читать заново при каждой проверке, в локальные не копировать.
    bool aborted = false;
    Track track;
};
extern State g_session;

// Признаки для цикла клиента - заново после смены формата или потока.
void refresh_flags();

inline bool source_aborted() {
    return g_session.req->src_aborted != nullptr && *g_session.req->src_aborted;
}

// Ход загрузки сэмплов клиенту: всего, в очереди, загружено.
void publish_load_progress();
void publish_meta(const TrackMeta& m);
void publish_progress(uint16_t all, uint16_t left, uint16_t done);
// Долгая работа ядра (распаковка, перевод модуля) - обслуживание по
// util::serve_long_work.
void serve_long_work(void*);

// Шаг фоновой догрузки (логика в ядре). false - ждать позицию, план кончился
// или источник закрыт: на false выходит цикл префетча.
// prefetch - фаза C, звука ещё нет: вытеснения нет никогда.
bool load_next_planned_sample(bool prefetch = false);
// Конец трека: клиенту и строка журнала.
void notify_ended(uint32_t played, bool song_ended);

// --- Потоки: журнал VGM, MP3, модуль трекера чипа ---

enum class FileKind : uint8_t { Song, Vgm, Mp3, Chiptune };
// Что за файл: песня для загрузчиков движка или поток. Форматы - по сборке
// (SOUNDSINTH_WITH_VGM, _CHIPTUNE, _MP3): выключенный не узнаётся.
FileKind file_kind();
// Загрузка в поток вида kind (не Song); nullptr - отказ, причина в
// track.load_result.
soundsinth::audio::StreamTrack* load_stream(FileKind kind);
// Модуль чипа внутри файла после отказа загрузчиков песен (песня с
// проигрывателем Z80). nullptr - не нашёлся, файл велик или чиптюна в
// сборке нет; причины отказа песен остаются.
soundsinth::audio::StreamTrack* load_embedded_chiptune();
// Шаг потока: дочитать журнал VGM, дописать журнал модуля или подкачать кольцо
// MP3. true - что-то сделано.
bool stream_feed();

// --- Журнал ---

// Отчёт об отказе загрузки: целиком со счётчиками, одним куском.
void report_load_failure();
void log_load_failure(uint16_t idx, const char* reason);
void log_tracker_load_stats();
// Отказы загрузки без плана (сэмплов больше kProgressiveSamplesMax): одна
// строка после цикла - первый отказ и сколько всего.
struct UnplannedFailures {
    uint32_t count           = 0;
    uint16_t first           = 0;
    const char* first_reason = nullptr;
};
void log_unplanned_failures(const UnplannedFailures& f, uint16_t total);
void log_evictions(uint16_t pos);
// План кончился: клиенту и строка итога догрузки.
void finish_plan();
void log_duration(uint32_t phase_a_ms);
void log_midi_stats();
// Время до первой ноты по частям (снос движка, план, префетч) и отказы префетча.
struct PrefetchReport {
    uint16_t samples;
    uint16_t positions;
    uint32_t prefetch_ms;
    uint16_t failed;
    uint32_t teardown_ms;
    uint32_t plan_ms;
};
void log_prefetch(const PrefetchReport& r);
// Старт по расчёту: сколько сэмплов дали бы первые позиции, байт файла
// загружено до звука и прогноз скорости для остатка.
// Итог потоков трека: сколько и опоздания к голосу.
void log_streams();
void log_start(uint16_t by_positions, uint32_t loaded_bytes, uint32_t forecast);

} // namespace player::session
