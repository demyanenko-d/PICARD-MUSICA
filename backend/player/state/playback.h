// SPDX-License-Identifier: MIT
#pragma once

// Воспроизведение между ядрами: поколение трека, конец и поток, флаги
// останова и паузы, просьбы клиента, рукопожатие загрузки с движком.

#include <atomic>
#include <cstdint>

#include "util/service.h"

#include "player/status.h"

namespace soundsinth::audio {
struct StreamTrack;
}

namespace player::state {

// Поля для клиентов - в player::PlaybackStatus (player/status.h); здесь
// имена для кода плеера.
using player::kUserVolumeAutoBit;
using player::kUserVolumeStepMask;

// 0 - ничего не загружено. Увеличивает Core1 (загрузка и эмуляция GS)
// после записи песни и памяти трека; Core0 (app_task) видит новое значение
// и собирает TrackerEngine поверх готовых g_song/g_track_memory. Хвост
// сэмплов может быть ещё не загружен - такие ноты молчат.
inline constexpr auto& g_song_generation = detail::g_playback_status.song_generation;

// Поколение, из песни которого движок собирать нельзя: её бросил сброс
// клиента или переписывает загрузка. Пишет основной поток Core1 - on_reset
// перед просьбой о сносе и track_load_begin после ожидания сноса; app_task
// такое поколение пропускает. Без него поколение, поднятое перед сбросом
// или отказом загрузки, собиралось бы на следующем обороте поверх
// брошенной или недогруженной песни.
extern std::atomic<uint32_t> g_stale_generation;

// Кадр конца трека для затухания шины (0 - нет). Пишет Core1 до
// g_song_generation (release), читает Core0 после неё.
extern std::atomic<uint32_t> g_track_end_frame;

// Длинное затухание перед кадром конца, в кадрах (0 - нет): трек из файла
// не обрывается на полном звуке. Пишется и читается там же, где
// g_track_end_frame.
extern std::atomic<uint32_t> g_track_end_fade;

// Трек этого поколения - поток (журнал VGM, MP3): объект в арене трека,
// Core0 ставит его источником шины вместо движка. nullptr - играет g_song.
// Пишется и читается там же, где g_track_end_frame.
extern std::atomic<soundsinth::audio::StreamTrack*> g_stream;

// Пишет Core0 (TrackerEngine::elapsed_frames()), читает Core1
// (периодический set_position()).
inline constexpr auto& g_playback_frames = detail::g_playback_status.playback_frames;

// Просьба снести движок. Ставит Core1: on_reset() на каждый 0x01 с шины
// (ESC без нового трека тоже глушит звук) и загрузка, которой мешает
// движок. Читает и сбрасывает app_task.
extern std::atomic<bool> g_teardown_requested;

// Пишет Core0 (app_task): true, когда TrackerEngine::song_ended() стал
// true. Читает Core1: кадр позиции (kStPosition) с PlaybackState::Ended.
// Сбрасывает track_load_begin, когда движок снят, иначе флаг прошлого
// трека перенёсся бы на следующий.
inline constexpr auto& g_song_ended = detail::g_playback_status.song_ended;

// Пишет Core1: true, когда трек доиграл - g_song_ended или отыграна
// вычисленная длительность одного прохода. Читает Core0 (app_task) и
// глушит выход.
//
// Движок на другом ядре, остановить его отсюда нельзя; достаточно заглушить
// вывод.
//
// Сбрасывает track_load_begin, как g_song_ended.
inline constexpr auto& g_playback_finished = detail::g_playback_status.playback_finished;
inline void mark_playback_finished() {
    g_playback_finished.store(true, std::memory_order_relaxed);
}

// Пауза по просьбе клиента: ставит Core1, исполняет app_task паузой микшера -
// выход гаснет затуханием, источники не зовутся, позиция стоит.
// Сбрасывается при смене трека.
inline constexpr auto& g_playback_paused = detail::g_playback_status.playback_paused;

// Громкость платы и AUTO VOLUME трека (set_user_volume): шаг 1..7 и
// авторегулировка. Начало - из настроек, клиент меняет до выключения платы,
// в настройки не пишется. Ставит Core1, исполняет цепочка звука.
inline constexpr auto& g_user_volume = detail::g_playback_status.user_volume;
// Авторегулировка сейчас включена - клиенту признаком позиции.
inline constexpr auto& g_auto_volume_on = detail::g_playback_status.auto_volume_on;
// Потоку трека (MP3) нечего играть: данные файла не приходят, часы стоят.
// Ставит цепочка звука, клиенту - признаком позиции.
inline constexpr auto& g_stream_starved = detail::g_playback_status.stream_starved;

// Позиция order, с которой движок начнёт песню при сборке; ставит
// restart_song_endless, снимает publish_loaded_track.
extern std::atomic<uint16_t> g_start_order;

// Песня в памяти играет заново с позиции order, без паузы и без конца трека
// (конец задаёт плеер GS): смена поколения, Core0 соберёт движок.
inline void restart_song_endless(uint16_t order = 0) {
    g_start_order.store(order, std::memory_order_relaxed);
    g_playback_paused.store(false, std::memory_order_relaxed);
    g_track_end_frame.store(0, std::memory_order_relaxed);
    g_song_generation.fetch_add(1, std::memory_order_release);
}

// Трек, поднятый, но ещё не собранный, не собирать; Core0 (app_task) сносит
// текущий движок. Зовёт клиент: сброс, остановка музыки, смена владельца памяти.
inline void forget_built_track() {
    g_stale_generation.store(g_song_generation.load(std::memory_order_relaxed), std::memory_order_relaxed);
    g_teardown_requested.store(true, std::memory_order_release);
}

// Выход приглушён (player::mute): исполняет Core0 приглушением микшера -
// музыка и источники смолкают затуханием, позиция идёт дальше. Отдельно
// от g_playback_paused.
inline constexpr auto& g_muted = detail::g_playback_status.muted;

// Перемотка вперёд: на сколько выходных отсчётов уехать, 0 - не просили.
// Ставит клиент (seek_forward), исполняет Core0. Сама прокрутка тиков долгая и
// движок трогает, поэтому идёт только под паузой: пока выход погашен,
// микшер источники не зовёт, и рендер движка не касается.
inline constexpr auto& g_seek_frames = detail::g_playback_status.seek_frames;

// Жив ли движок: взводится до создания TrackerEngine, снимается после
// его сноса. По нему загрузка ждёт сноса (track_load_begin): сброс с шины
// приходит заранее, Core0 обрабатывает его не мгновенно, а у эмуляции GS
// отдельного сброса нет вовсе. Без ожидания разбор переписывал бы Song и
// память трека под играющим движком.
inline constexpr auto& g_engine_alive = detail::g_playback_status.engine_alive;

// Идёт загрузка трека, движок собирать нельзя. Взводит track_load_begin,
// снимает track_load_end.
//
// Без запрета движок, собранный посреди загрузки, играл бы из ещё не
// загруженной песни, а разбор переписывал бы Song и страницы PSRAM под
// ним: голос уходит по мёртвому указателю (отказ шины в voice_render на
// чтении страницы сэмпла).
inline constexpr auto& g_load_in_progress = detail::g_playback_status.load_in_progress;

// Начать загрузку трека в память, которую читает движок: запретить сборку
// нового и дождаться сноса текущего. service зовётся на каждом круге
// ожидания - обслуживать шину, пока Core0 снимает движок (может быть
// nullptr). Снять запрет - track_load_end(), и после отказа тоже; движок
// соберётся по следующей смене поколения.
//
// Порядок как у двух флагов Деккера, всё seq_cst: здесь запись
// g_load_in_progress, потом чтение g_engine_alive; в app_task запись
// g_engine_alive, потом чтение g_load_in_progress. Либо Core0 увидит
// запрет и не соберёт движок, либо здесь увидим живой движок и дождёмся
// сноса.
void track_load_begin(util::ServiceFn service, void* user);

// Признаки транспорта прошлого трека - с нуля: конец песни, доиграл, пауза
// (новый трек её не наследует), перемотка. Зовут начало загрузки и живой
// сеанс.
void reset_transport();
void track_load_end();

// Один шаг того же рукопожатия, без ожидания: запретить сборку и, если
// движок жив, попросить Core0 снести его. true - движок снят и не
// соберётся, пока запрет стоит. Для опроса из цикла (резерв GS);
// track_load_begin зовёт его в своём цикле ожидания.
bool try_stop_engine_for_load();

// Сторона Core0 того же рукопожатия: объявить движок живым и проверить
// запрет загрузки. false - загрузка идёт, движок снова не живой, собирать
// нельзя.
bool try_mark_engine_alive();

// Трек в памяти готов играть: счётчик воспроизведения с нуля, конец трека
// (0 - конец задаёт плеер GS), смена поколения - по ней Core0 соберёт
// движок или, если дан stream, поставит источником его. Основной поток Core1,
// после track_load_end; не из обработчиков.
//
// Счётчик обнуляется здесь: до сборки нового движка в нём значение прошлого
// трека, и "доиграл" сработал бы сразу. До track_load_begin нельзя: Core0 до
// сноса движка допишет старое значение.
void publish_loaded_track(uint32_t end_frame, soundsinth::audio::StreamTrack* stream = nullptr, uint32_t end_fade = 0);
// Длина играющего трека стала известна по ходу игры.
void publish_track_end(uint32_t end_frame, uint32_t end_fade);
// Модуль GS принят и разобран, но не играет до #31/#65: то же, что
// publish_loaded_track, без смены поколения - движок не собирается.
void stage_loaded_track();

// Битовая карта "сэмпл держит живой голос сейчас", включая хвосты NNA.
// Такие сэмплы вытеснять нельзя: Voice держит свои first_page/page, и
// удаление записи из каталога голос не остановит - он пойдёт по
// освобождённым и, возможно, переиспользованным страницам.
//
// Сэмплы с индексом >= kSamplesInUseBits в карту не попадают; читатель
// обязан считать их всегда занятыми.
inline constexpr uint16_t kSamplesInUseBits  = 512;
inline constexpr uint16_t kSamplesInUseWords = kSamplesInUseBits / 32;
extern std::atomic<uint32_t> g_samples_in_use[kSamplesInUseWords];

// true, пока Core1 догружает сэмпл фоном под звук; пишет Core1, читает
// Core0. Заминки вывода только в окне догрузки - конкуренция за PSRAM, а
// не битые сэмплы.
inline constexpr auto& g_background_loading = detail::g_playback_status.background_loading;

} // namespace player::state
