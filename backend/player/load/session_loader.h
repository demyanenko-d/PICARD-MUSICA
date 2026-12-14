// SPDX-License-Identifier: MIT
#pragma once

// Загрузка и разбор трека поверх любого ByteSource.
//
// Формат определяется не по расширению (в протоколе нет имени файла) и не
// отдельной таблицей сигнатур: каждый загрузчик сам проверяет сигнатуру и
// чисто отказывает (false + error_out). run_session_load() пробует их по
// очереди, от самых специфичных сигнатур (MThd, IMPM, XM, SCRM) к MOD с
// самой широкой эвристикой на смещении 1080, и берёт первый успешный.

#include <cstdint>

#include "util/service.h"

#include "core/sequencer/song_duration.h"
#include "core/model/song.h"
#include "core/io/byte_source.h"
#include "core/memory/track_memory.h"

#include "player/load/progressive_loader.h" // PlanArrays
#include "player/load/sample_prefetch.h"

namespace soundsinth::midi::bank {
struct Bank;
}

namespace player::load {

// Каким загрузчиком разобран трек: PCM сэмплов догружается позже тем же
// загрузчиком. Vgm, Mp3 и Chiptune - потоки без песни и сэмплов, их кладут
// свои загрузчики, не run_session_load.
enum class TrackFormat : uint8_t { None, Midi, It, Xm, S3m, Mod, Vgm, Mp3, Chiptune };

// Банк инструментов для .mid, ставится раз при старте: с карты, без неё -
// из флеша. Без банка .mid отвергается до разбора.
void session_loader_set_bank(const soundsinth::midi::bank::Bank* bank);

// Чем занять долгие проходы разбора. Проход длительности идёт по всему
// треку и на плате занимает секунды, а цикл Core1 всё это время не
// крутится: эмулятор карты стоит, и заказ сектора от esxDOS ждёт конца.
// Ставит сеанс машины; у ПК пусто.
void session_loader_set_service(util::ServiceFn fn, void* user);

inline constexpr uint8_t kLoaderCount = 5;

// Имя i-го загрузчика в порядке попыток ("MIDI", "IT", ...) - подпись к
// SessionLoadResult::attempt_errors[i].
const char* session_loader_name(uint8_t i);

// Итог run_session_load; заполняется всегда.
struct SessionLoadResult {
    TrackFormat format = TrackFormat::None;
    // Один проход песни в выходных отсчётах, до повтора (order_pos, row):
    // секвенсор песню сам не заканчивает. По ней вызывающий видит конец трека
    // и время для хоста.
    uint32_t total_frames = 0;
    soundsinth::engine::DurationStats duration; // как кончился проход длительности
    // Отказ: причина последнего загрузчика.
    const char* error = nullptr;
    // Почему отказал каждый загрузчик, в порядке session_loader_name(). Одной
    // последней причины мало: на файле с сигнатурой IMPM она "unknown or
    // unsupported MOD signature", настоящая не видна.
    const char* attempt_errors[kLoaderCount] = {};
    // Сколько сэмплов собрал план, если вызывающий дал под него массивы.
    // Делит на префетч и сортирует вызывающий: граница префетча известна
    // только ему.
    //
    // plan_usable - проход дошёл до повтора или конца песни. Упёрся в
    // предел (строк, тиков, кадров) или буфера не было - план неполон, и
    // брать его нельзя: сэмплы непройденного хвоста в нём не отмечены.
    uint16_t plan_count = 0;
    bool plan_usable    = false;
};

// Сбрасывает mem и Song, пробует загрузчики по очереди, при успехе считает
// длительность. Хосту ничего не сообщает. metadata_only: без PCM сэмплов,
// их тянет load_track_sample(); длительность верна, она по паттернам.
// plan - массивы плана (plan_arrays_of, plan_arrays_in). Даны - план
// собирается проходом длительности, и второго обхода песни не нужно.
// use_map_out (может быть nullptr) - карта позиций к плану, блок страниц
// PSRAM трека до его смены; words nullptr - места нет или план неполон.
bool run_session_load(soundsinth::io::ByteSource src, soundsinth::memory::TrackMemory& mem, soundsinth::model::Song& out_song, SessionLoadResult& result,
                      bool metadata_only = false, const PlanArrays& plan = PlanArrays{}, UseMap* use_map_out = nullptr);

// PCM одного сэмпла загрузчиком, которым разобран трек. Только после
// run_session_load(metadata_only = true).
bool load_track_sample(TrackFormat format, soundsinth::io::ByteSource src, soundsinth::memory::TrackMemory& mem, const soundsinth::model::Song& song,
                       uint16_t sample_index, const char** reason_out = nullptr);

} // namespace player::load
