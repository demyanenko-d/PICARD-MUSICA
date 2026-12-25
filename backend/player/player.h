// SPDX-License-Identifier: MIT
#pragma once

// Плеер для клиентов: трек из любого источника - разбор, план, префетч,
// старт звука, фоновая догрузка, дочитывание потоков, конец трека.
//
// Клиент (связь с внешним устройством, свой интерфейс, тест) зовёт эти
// функции из одного контекста - контекста управления; обратные вызовы
// TrackClient приходят оттуда же. Звук идёт в своих задачах.

#include <cstdint>

#include "util/service.h"

#include "core/io/byte_source.h"
#include "core/memory/track_memory.h"
#include "core/model/song.h"

#include "player/load/session_loader.h"

namespace soundsinth::vgm {
class Player;
}
namespace soundsinth::mp3 {
struct Track;
}
namespace soundsinth::chiptune {
struct Track;
}

namespace player {

// Что о треке известно после разбора или загрузки потока. Указатели живут
// до закрытия трека; ненужные виду трека - nullptr.
struct TrackMeta {
    load::TrackFormat format = load::TrackFormat::None;
    uint32_t total_frames    = 0;
    // Длина и счётчики песни (file_song) - тоже; иначе только сведения о треке.
    bool file_info                              = true;
    const soundsinth::model::Song* file_song    = nullptr;
    const soundsinth::model::Song* song         = nullptr; // у потоков - nullptr
    const soundsinth::vgm::Player* vgm          = nullptr;
    const soundsinth::mp3::Track* mp3           = nullptr;
    const soundsinth::chiptune::Track* chiptune = nullptr;
};

// Клиент трека: обратные вызовы холодного пути. Любой может быть nullptr.
struct TrackClient {
    void* user                                   = nullptr;
    void (*meta)(void* user, const TrackMeta& m) = nullptr;
    // Ход загрузки: всего, осталось, готово (сэмплы плана; у потока - КБ).
    void (*progress)(void* user, uint16_t all, uint16_t left, uint16_t done) = nullptr;
    // План загружен целиком - до строки плеера об этом.
    void (*plan_done)(void* user) = nullptr;
    // Отчёт об отказе загрузки: строки клиента - после строк плеера.
    void (*failure_report)(void* user) = nullptr;
    // Окон источника, не накрывших запрос, - в строку отказа сэмпла.
    uint32_t (*source_misses)(void* user) = nullptr;
    // Трек кончился: доиграл до длины или секвенсор объявил конец. Один раз.
    void (*ended)(void* user, uint32_t played_frames) = nullptr;
};

// Запрос живёт у клиента, пока трек открыт (до track_close или следующего
// трека): плеер держит указатель на него.
struct TrackRequest {
    soundsinth::io::ByteSource src;
    uint32_t length       = 0;
    load::LoadOrder order = load::LoadOrder::ByFile;
    // Песня из плейлиста хоста (0x07): 0xFFFF - подбор; длина и затухание, с.
    uint16_t song           = 0xffff;
    uint16_t song_seconds   = 0;
    uint8_t song_fade       = 0;
    const bool* src_aborted = nullptr; // источник оборван (сброс у клиента); nullptr - не бывает
    util::ServiceFn wait    = nullptr; // обслуживание, пока загрузка ждёт данных
    void* wait_user         = nullptr;
    TrackClient client;
};

enum class LoadOutcome : uint8_t { Playing, Interrupted, Failed };

// Память трека: арены и PSRAM. Создаёт точка сборки до старта задач;
// клиент берёт из неё свои блоки (приём модуля GS, буферы живых чипов,
// конфигуратор).
namespace detail {
extern soundsinth::memory::TrackMemory g_track_memory;
extern soundsinth::model::Song g_song;
} // namespace detail
inline soundsinth::memory::TrackMemory& track_memory() {
    return detail::g_track_memory;
}

// Банки инструментов: checked - открытие прошло (через сотни мс после
// старта), до этого card и flash ничего не значат. Банк с карты играет
// .mid файлом, флеш-банк нужен живому MIDI.
struct BankPresence {
    bool checked = false;
    bool card    = false;
    bool flash   = false;
};
BankPresence bank_presence();

// Признаки трека, которые цикл клиента проверяет на каждом витке: чтение
// без вызова. Пишет только плеер.
namespace detail {
struct TrackFlags {
    bool playing      = false;
    bool needs_source = true;
    bool has_plan     = false;
};
extern TrackFlags g_track_flags;
} // namespace detail

// Новый трек, шаг 1: закрыть прошлый и дождаться сноса движка, крутя wait.
// Возврат - сколько ждали, мс.
uint32_t track_begin(util::ServiceFn wait, void* user);
// Шаг 2: разбор, план, префетч и старт звука. Interrupted - track_abort или
// обрыв источника посреди загрузки (не отказ, отчёта нет); Failed - отчёт об
// отказе уже в журнале.
LoadOutcome track_load(const TrackRequest& r, uint32_t teardown_ms);
// Клиент ушёл от трека (сброс): загрузка и догрузка встают, звук гаснет.
// Можно звать изнутри ожиданий загрузки.
void track_abort();
// Снять трек и его догрузку; строка журнала - если трек был. who - кто снял.
void track_drop(const char* who);
// Закрыть источник и состояние трека без строки.
void track_close();
// Трек загружен и мог начать играть.
inline bool track_playing() {
    return detail::g_track_flags.playing;
}
// Шаг фоновой работы: догрузка сэмпла по плану или дочитывание потока.
// true - работа была. Звать, пока track_playing().
bool track_step();
// Фоновой работе трека нужен источник: сэмплы файла, журнал VGM,
// кольцо MP3. Сэмплы .mid идут из банка, модулю чипа догружать нечего.
inline bool track_needs_source() {
    return detail::g_track_flags.needs_source;
}
// Трек играет: проверка конца. true - кончился (ended уже позван).
bool track_poll_end();
// Живой режим снял файловый трек: ended сразу, конец больше не наступит.
void track_taken_by_live();
// Длина трека в кадрах; 0 - неизвестна.
uint32_t track_total_frames();
// Полоса загрузки потока (VGM - файл в КБ, MP3 - кольцо): false - трек не
// поток или поток дочитан.
bool track_stream_progress(uint16_t& all, uint16_t& left, uint16_t& done);
// Трек есть и план не пуст (догрузка идёт или может пойти).
inline bool track_has_plan() {
    return detail::g_track_flags.has_plan;
}

// --- Образ трека целиком в памяти клиента (модуль GS) ---
// Память клиент уже взял (track_memory()); источник - поверх неё. Порядок:
// image_hold, освободить прежний образ, image_parse, image_stage при
// успехе, image_release в любом случае.

// Запретить сборку движка и дождаться сноса текущего, крутя wait.
// Признаки транспорта прошлого трека - с нуля.
void image_hold(util::ServiceFn wait, void* user);
// Шаг того же без ожидания - для опроса из цикла клиента. true - движок
// снят и не соберётся до image_release.
bool image_hold_try();
// Снять запрет: движок соберётся по следующей смене поколения.
void image_release();
// Разбор образа тем же загрузчиком, что у трека из файла; quirks - к
// песне при успехе. Встроена: своего кадра на стеке разбора не добавляет.
inline bool image_parse(soundsinth::io::ByteSource src, soundsinth::model::QuirkFlags quirks, load::SessionLoadResult& out) {
    const bool ok = load::run_session_load(src, detail::g_track_memory, detail::g_song, out, /*metadata_only=*/false);
    if (ok) detail::g_song.quirks |= quirks;
    return ok;
}
// Разобранный образ - трек: счётчики с нуля, но играть не начинает -
// старт и конец задаёт клиент.
void image_stage();
// Песня трека: журнал и сведения клиента.
inline const soundsinth::model::Song& track_song() {
    return detail::g_song;
}

} // namespace player
