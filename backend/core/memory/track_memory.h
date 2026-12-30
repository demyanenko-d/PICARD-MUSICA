// SPDX-License-Identifier: MIT
#pragma once

// Буферы SRAM трека: один пул, снизу арена метаданных, сверху вниз -
// временные буферы загрузки и игры (TrackScratch); встреча - отказ.
// loader_scratch_buffer отдельно: разбор заголовков, затем план догрузки.

#include <cassert>
#include <cstdint>

#include "platform/memory.h"

#include "core/memory/arena.h"
#include "core/memory/psram_store.h"
#include "core/memory/sample_cache_catalog.h"

namespace soundsinth::midi::bank {
struct BankDecodeTable;
}

namespace soundsinth::memory {

// 64 КБ: живые чипы, самый тяжёлый .mid и ревербератор с хорусом вместе
// (static_assert ниже); живой MIDI - около 28 КБ, тоже с ревербератором.
inline constexpr uint32_t kResidentMetadataBytes = 65536;
// Окно сменного кода в верхе пула: трек, которому нужен такой код, отдаёт
// его до своего конца. Самый большой код - ядро 68000 (SNDH), 15.4 КБ.
inline constexpr uint32_t kHotWindowBytes = 16u * 1024u;
// Паттерн целиком: заголовок, строки и словарь. Худший по архиву из 121750
// файлов - 24258 байт (orb_shy.it), словарь до 13746, строки до 19890.
inline constexpr uint32_t kPatternPackBufferBytes = 30u * 1024u;
static_assert(kPatternPackBufferBytes <= 65536u, "offsets inside a pattern block are 16-bit");

// Временные буферы загрузчика IT (заголовок инструмента, строка паттерна,
// около 2 КБ), после загрузки - план догрузки сэмплов: три массива по 810
// сэмплов, 4860 байт, он и задаёт размер. Каждое место проверяет static_assert.
inline constexpr uint32_t kLoaderScratchBytes = 4864;

// Перепаковка сэмплов: сырой кусок 8192 и кусок PCM 8192; у сжатого IT
// вместо сырого куска - скользящее окно 8192. Точки Dpcm8 идут сразу в PSRAM.
inline constexpr uint32_t kSampleRepackBufferBytes = 16u * 1024u;

// Сектор карты при проверке носителя на старте.
inline constexpr uint32_t kBootSectorBytes = 512;

// Настройки при старте: блок для записи, текст файла и состояние тома
// FatFs. Постоянного места им не надо - живут они одну загрузку, а на
// стеке Core0 до планировщика всего 4 КБ.
inline constexpr uint32_t kConfigBytes = 4096 + 8192 + 1024;
static_assert(kConfigBytes <= kResidentMetadataBytes, "the startup config buffer fits the empty arena");

// Проход секвенсора: отметки посещённых (order_pos, row) 256x256 бит,
// отпечатки строк при идущих петлях (1536 слов) и PlayState прохода. Размер
// держит static_assert у прохода; меньше kPlayScratchBytes, пик пула тот же.
inline constexpr uint32_t kDurationPassBytes = 8192 + 6144 + 1024;

// Ревербератор движка (12620 Б при половинной частоте), хорус (2060 Б), эхо
// (40 Б, линия в PSRAM) и их шины (по кадру буфера на int32). Размер держит static_assert у движка.
inline constexpr uint32_t kPlayScratchBytes = 12620 + 2060 + 40 + 3 * 1024;
static_assert(kDurationPassBytes <= kPlayScratchBytes, "the duration pass must not raise the peak of the metadata pool");

// Проигрыватели модулей чиптюна (Modules), пока модуль переводится в
// журнал VGM: живёт один проигрыватель (объединение), около 10 КБ. Размер
// держит static_assert у загрузки.
inline constexpr uint32_t kAyModuleScratchBytes = 10240;
static_assert(kAyModuleScratchBytes <= kResidentMetadataBytes, "the module players fit the metadata pool");

// Метаданные самого тяжёлого .mid: music/src/midi_heavy 001, GeneralUser GS
// (замер 2026-12-20; инструменты, сэмплы и keymap - в PSRAM).
inline constexpr uint32_t kHeaviestMetadataBytes = 15552;
// Живые чипы машины держат записи в начале арены (arena_keep) и при смене
// трека не отдают. Потолок худшего набора; доли чипов сверяет
// machine/live/live_keep.h, каждое место keep - свою.
inline constexpr uint32_t kLiveKeepBytes = 18432;
static_assert(kResidentMetadataBytes >= kLiveKeepBytes + kHeaviestMetadataBytes + kPlayScratchBytes,
              "the metadata pool must also hold the reverb scratch, or the heaviest track plays dry without saying so");
static_assert(kResidentMetadataBytes >= kLiveKeepBytes + kHeaviestMetadataBytes + kDurationPassBytes,
              "the metadata pool must also hold the duration pass, or the heaviest track reports zero length");

// Владелец временного буфера. Порядок объявления - порядок по времени.
enum class Scratch : uint8_t {
    None,
    BootSector,   // сектор 0 карты, до первой загрузки
    Config,       // блок настроек и текст файла, при старте
    Unpack,       // таблицы распаковки gzip журнала VGM, внутри загрузки
    AyModule,     // проигрыватели модуля AY, пока модуль переводится в журнал VGM
    PatternPack,  // упаковщик паттернов, внутри load()
    DurationPass, // длительность и упреждение: после разбора, до перепаковки
    SampleRepack, // перепаковка PCM в резидентный кодек
    Play,         // ревербератор, хорус и их шины: от сборки движка до сноса
    Tools,        // инструменты конфигуратора: трека в этом режиме нет
};

// Своей памяти у временных буферов нет: своя стоила бы 30 КБ SRAM постоянно.
inline constexpr size_t kScratchAlign = 8; // начало временного буфера
struct TrackScratch {
    Arena* arena   = nullptr;
    Scratch tenant = Scratch::None;
};

// Занять временный буфер. nullptr - арена доросла, места нет; вызывающий
// обязан это проверить и отказать с причиной.
//
// Буферы загрузки сменяют друг друга молча: они последовательны по
// построению. Занять под играющим ревербератором - ошибка, её ловит проверка.
inline uint8_t* scratch_take(TrackScratch& s, Scratch who, uint32_t bytes) {
    assert(s.tenant != Scratch::Play && "the pool is held by the reverb of the playing track");
    // Проверки до арифметики: разность беззнаковая, и при незаданном пуле
    // (capacity 0) она завернулась бы в огромное смещение.
    if (s.arena == nullptr || s.arena->base == nullptr || s.arena->capacity < bytes) return nullptr;
    Arena& a         = *s.arena;
    const size_t top = (a.capacity - bytes) & ~(kScratchAlign - 1);
    if (top < a.offset) return nullptr;
    a.floor  = top;
    s.tenant = who;
    arena_note_peak(a);
    return a.base + top;
}

// Занять всё свободное между ареной и вершиной, но не больше want; got -
// сколько выдано. Для буферов, которым точный размер не нужен:
// упаковщик паттернов отказывает сам, если содержимое не влезло, а на
// файле с большой ареной лишние килобайты ему и не нужны. Арена при
// занятом буфере не растёт - иначе места не осталось бы ей.
//
// nullptr - свободного нет вовсе.
inline uint8_t* scratch_take_upto(TrackScratch& s, Scratch who, uint32_t want, uint32_t& got) {
    got = 0;
    // Пул и место проверяет scratch_take; здесь - только до вычитания.
    if (s.arena == nullptr || s.arena->capacity <= s.arena->offset) return nullptr;
    const size_t free_bytes = (s.arena->capacity - s.arena->offset) & ~(kScratchAlign - 1);
    if (free_bytes == 0) return nullptr;
    got              = static_cast<uint32_t>(free_bytes < want ? free_bytes : want);
    uint8_t* const p = scratch_take(s, who, got);
    if (p == nullptr) got = 0;
    return p;
}

// Освободить временный буфер: место возвращается арене. Зовут конец загрузки и снос движка.
inline void scratch_leave(TrackScratch& s, [[maybe_unused]] Scratch who) {
    assert(s.tenant == who && "the wrong tenant is moving out");
    s.arena->floor = s.arena->capacity;
    s.tenant       = Scratch::None;
}

// Освободить при любом владельце: зовёт отказ загрузки, путей отказа
// десятки, и каждый обязан вернуть место арене.
inline void scratch_release_all(TrackScratch& s) {
    if (s.arena != nullptr) s.arena->floor = s.arena->capacity;
    s.tenant = Scratch::None;
}

struct TrackMemory {
    // Пул: снизу метаданные трека, сверху временные буферы.
    Arena resident;

    // Вид на вершину того же пула; своей памяти нет. Порядок буферов по
    // времени - в Scratch.
    TrackScratch scratch;

    // Буферы постоянного размера на время разбора заголовков IT
    // (ItLoaderScratch), затем план догрузки. kLoaderScratchBytes, постоянный
    // блок PSRAM от track_memory_create: читает и пишет только Core1.
    // Без инициализатора: с ним объект целиком (20 КБ, отметки PSRAM
    // ненулевые) уходит из .bss в .data.
    uint8_t* loader_scratch_buffer;

    PsramStore psram;
    SampleCacheCatalog sample_cache;

    // Таблица распаковки банка (8 КБ) - в арене resident, строит загрузчик
    // .mid; живёт до смены трека. Трекерным файлам не нужна.
    const midi::bank::BankDecodeTable* bank_table = nullptr;
};

void track_memory_create(TrackMemory& mem);
void track_memory_destroy(TrackMemory& mem);

// Смена трека: сброс арены метаданных, каталога сэмплов и распределителя
// PSRAM; буферы загрузчика не трогаются. Остановка движка, слив
// BufferPool, загрузка и старт - снаружи, функция о движке не знает.
// Фоновая догрузка прошлого трека к вызову закрыта: иначе она пишет в сброшенное.
void track_memory_reset_for_new_track(TrackMemory& mem);
// Отдать верх пула окну сменного кода и загрузить в него код; до сброса на
// новый трек. false - арена уже доросла до окна.
bool track_memory_hot_code(TrackMemory& mem, platform::HotCode which);

// Отладочная заливка перед сбросом: арена словами 0xDEADBEEF, PSRAM - как
// psram_poison_track.
void track_memory_poison(TrackMemory& mem);

} // namespace soundsinth::memory
