// SPDX-License-Identifier: MIT
#pragma once

// ПК-плеер: ключи командной строки и общие части - загрузка песни, рендер,
// потоковые форматы, отчёты. main.cpp ведёт задачу по ключам.

#include <cstdint>
#include <string>
#include <vector>

#include "core/audio/mixbus.h"
#include "core/io/byte_source.h"
#include "core/memory/track_memory.h"
#include "core/midi/bank_reader.h"
#include "core/model/song.h"
#include "player/audio/buffer_pool.h"

namespace soundsinth::engine {
class TrackerEngine;
struct DurationStats;
} // namespace soundsinth::engine

namespace pc::app {

// Глубина разводки каналов MOD в процентах, как MOD_PANNING на плате.
extern uint8_t g_mod_pan;
// Лесенка у MOD через настройку движка, как MOD_INTERPOLATION=0 на плате.
extern bool g_mod_steps;
// Срез ФВЧ выхода, Гц; меньше нуля - как задала песня.
extern int32_t g_highpass_hz;
// --auto-volume - авторегулировка громкости шины, как настройка AUTO_VOLUME
// платы.
extern bool g_auto_volume;

// Банк инструментов для .mid - файл .mid несёт только номера программ.
// Задаётся ключом --bank и живёт всё время работы плеера.
extern std::vector<uint8_t> g_bank_bytes;
extern soundsinth::midi::bank::Bank g_bank;

inline constexpr uint32_t kSampleRate = 44100;

struct AppArgs {
    const char* wav_path        = nullptr;
    const char* list_image_path = nullptr;
    const char* play_file_path  = nullptr; // файл MOD/S3M/XM/IT/MID
    double seconds              = 3.0;
    bool seconds_explicit = false; // --seconds задан явно - иначе для --play-file длина трека вычисляется автоматически (см. compute_song_total_frames)
    const char* by_channel_dir = nullptr; // --by-channel-dir - вдобавок к обычному сведению, по одному WAV на канал (сверка с другими плеерами)
    // --psram-kb - сколько PSRAM отдать треку. 0 = столько же, сколько на
    // плате без карты. Нужно, чтобы воспроизвести условия платы: там из
    // хранилища вырезан хвост под таблицы банка с карты, и трек, который
    // влезает на ПК, на плате может не влезть. Без этого ключа разница
    // ловилась бы только на слух и только на железе.
    uint32_t psram_kb = 0;
    // Упреждение догрузки .mid в секундах, ноль - значение прошивки
    // (SOUNDSINTH_MIDI_PREFETCH_SECONDS). Задаёт и объём загрузки до старта,
    // и дальность фоновой догрузки; подбирается перебором на файле, который
    // не влезает в память.
    uint32_t prefetch_seconds = 0;
    // --prefetch-positions N - грузить только сэмплы первых N order-позиций
    // и играть, как это делает плата (фаза C session_orchestrator.cpp), без
    // фоновой догрузки. Нужно, чтобы "начало играет не тем составом" можно
    // было воспроизвести на ПК и посмотреть глазами, а не ловить на слух на
    // железе.
    // Умолчание - строгий путь: не влез хоть один сэмпл - трек не грузится
    // и играет тестовый синус. Это выбор пользователя: неполный состав на
    // слух опознать трудно, а синус в наборе виден сразу. Плату этим путём
    // не моделируем - она играет тем, что поместилось; для такой сверки есть
    // --partial.
    uint16_t prefetch_positions = 0;
    bool progressive            = false;
    // --voice-cull - сброс лишних голосов при перегрузке, как на плате.
    // На ПК он выключен нарочно (рендер должен быть воспроизводимым), и
    // из-за этого разница "на плате звучит не так" пряталась.
    bool voice_cull = false;
    // --trace-rows - при рендере в WAV печатать время, позицию порядка и
    // строку при каждой смене строки: сверка хода паттернов с другим плеером.
    bool trace_rows = false;
    // --no-limiter - выключить лимитер и мягкое насыщение даже там, где
    // загрузчик их просит: перегруз обрезается полкой. Нужно, чтобы отделить
    // их вклад от свойств материала.
    bool no_limiter   = false;
    uint8_t ay_stereo = 0;     // модули AY: 0 ACB, 1 ABC, 2 моно (config::AyStereo)
    bool ay_ym        = false; // модули AY: уровни YM2149
    // --song, --song-seconds, --song-fade: песня из плейлиста (KSS), как
    // команда 0x07 хоста.
    uint16_t song         = 0xffff;
    uint16_t song_seconds = 0;
    uint8_t song_fade     = 0;
    const char* save_log  = nullptr; // модули чипов: журнал VGM в этот файл
    // --linear-interp - линейная интерполяция даже там, где загрузчик
    // просит эрмитову (kQuirkHermiteInterpolation, .mid): для сравнения на
    // слух и замером.
    bool linear_interp     = false;
    bool hermite_interp    = false; // эрмитова и там, где формат её не ставит
    int32_t comp_threshold = 0;     // --comp; 0 - ключа нет, ступень лимитера выключена
    int32_t comp_amount    = 0;
    // --sample-report - построчно: что загрузчик просил у банка, сколько
    // это весит и чем кончилось. По сводке "не загрузилось N" не видно,
    // что конкретно грузится.
    const char* sample_report = nullptr;
    // --unused-samples - сверка "что загрузчик положил в трек" с "на что
    // есть ссылка в паттернах": платим ли мы памятью за сэмплы, которые
    // не прозвучат ни разу.
    bool unused_samples = false;
    // --load-plan - очередь фоновой догрузки против порядка игры. Плата
    // держит упреждение (lead_positions) и грузит план строго по очереди,
    // а сам план отсортирован по смещению в файле. Ключ считает, кого
    // из-за этого не окажется в памяти к первой ноте.
    bool load_plan = false;
    // --board-load - загрузка как на плате (session_orchestrator.cpp): память
    // трека того же объёма (банк с карты, то есть больше 14 МБ, отнимает
    // хвост под свои таблицы), метаданные, план, префетч первых позиций, а
    // остальное догружается по ходу рендера с вытеснением отыгравших
    // (io/progressive_loader.h). Что не успело или не влезло, молчит, как на
    // плате, и считается в сводке. --load-kbps - скорость источника в КБ/с
    // для догрузки (0 - по умолчанию: 200 у трекеров по шине, 1000 у .mid).
    bool board_load    = false;
    uint32_t load_kbps = 0;
    // --soft-knee ДОЛЯ - порог мягкого насыщения в долях шкалы для сравнения
    // на слух. 0 - умолчание шины.
    double soft_knee = 0.0;
    // --through-pool - рендер в WAV через RenderTask и пул буферов, как на
    // плате, и круги создания-остановки RenderTask (render_through_pool).
    bool through_pool = false;
    // --then ФАЙЛ - смена трека как на плате: --play-file играет 5 с через
    // шину, снос (затухание, снятие источника, деструктор движка), затем
    // ФАЙЛ в ту же память и ту же шину, его рендер - в --render-wav. Он
    // обязан совпасть с рендером ФАЙЛА на свежих объектах: разница -
    // состояние, перешедшее от прошлого трека.
    const char* then_path = nullptr;
    // Образ ПЗУ ритм-сэмплов YM2608 (8192 байта) для журналов VGM.
    const char* rhythm_rom_path = nullptr;
    // --vgm-loading N - VGM загрузчиком по ходу игры, как на плате: файл
    // приходит со скоростью N байт в секунду; 0 - до каждого куска рендера
    // дочитывается всё. -1 - загрузка целиком (по умолчанию).
    int32_t vgm_loading_bps = -1;
};

// Разбор ключей. Возвращает -1, если можно работать, иначе код выхода.
int parse_args(int argc, char** argv, AppArgs& args);

// Расширение файла -> загрузчик формата: same логика, что в
// backend/ports/pc/tools/mass_load_scan.cpp, но без обхода каталогов - путь
// приходит явно из --play-file. Проблема с Unicode-именами, ради которой
// там заведён ends_with_ci, для одиночного явно заданного пути не
// актуальна.
enum class SongFormat { Mod, S3m, Xm, It, Midi, Unknown };

// song_load.cpp
bool ends_with_ci(const std::string& path, const char* suffix);
SongFormat song_format_from_extension(const std::string& path);
bool load_song(const char* path, std::vector<uint8_t>& file_bytes, soundsinth::memory::TrackMemory& mem, soundsinth::model::Song& song, const char** error_out,
               bool metadata_only = false);
bool load_planned_samples(SongFormat fmt, soundsinth::io::ByteSource src, soundsinth::memory::TrackMemory& mem, const soundsinth::model::Song& song,
                          uint16_t& loaded_out, uint16_t& failed_out);

// image_list.cpp
void list_image(const char* image_path);

// render.cpp
void apply_soft_curve(soundsinth::audio::MixBus& bus, const AppArgs& args, bool verbose);
void bus_auto_volume(soundsinth::audio::MixBus& bus, bool format_limiter);
// Источник трека на шину и её настройки по песне и ключам. overrides -
// ещё --soft-knee и --comp.
void bus_attach_track(soundsinth::audio::MixBus& bus, soundsinth::engine::TrackerEngine& engine, const soundsinth::model::Song& song, const AppArgs& args);
void bus_apply_overrides(soundsinth::audio::MixBus& bus, const AppArgs& args, bool verbose);
void render_to_wav(soundsinth::audio::MixBus& bus, const char* path, uint32_t total_frames, void (*per_block)(void*, uint32_t) = nullptr,
                   void* per_block_user = nullptr);
void play_live(soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool, double seconds);
void render_by_channel(const AppArgs& args, soundsinth::audio::MixBus& bus, soundsinth::memory::TrackMemory& mem, const soundsinth::model::Song& song,
                       soundsinth::engine::TrackerEngine*& engine, uint32_t total_frames);

// render_pool.cpp
void render_through_pool(soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool, const char* path, uint32_t total_frames);

// stream_play.cpp - форматы мимо трекерного движка; не возвращаются.
void play_vgm(const AppArgs* args, soundsinth::memory::TrackMemory& mem, soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool);
void play_chiptune(const AppArgs* args, soundsinth::memory::TrackMemory& mem, soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool, bool search);
void play_mp3(const AppArgs* args, soundsinth::memory::TrackMemory& mem, soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool);

// reports.cpp - сводки по ключам.
void report_prefetch(const AppArgs& args, soundsinth::memory::TrackMemory& mem, soundsinth::model::Song& song);
void report_load_plan(const AppArgs& args, soundsinth::memory::TrackMemory& mem, const soundsinth::model::Song& song);
void report_track(const AppArgs& args, soundsinth::memory::TrackMemory& mem, const soundsinth::model::Song& song, bool is_midi);
void report_render(soundsinth::audio::MixBus& bus, const soundsinth::engine::TrackerEngine* engine, uint32_t total_frames, double render_s);

} // namespace pc::app
