// SPDX-License-Identifier: MIT
#pragma once

// Промежуточное представление, в которое загрузчики MOD/S3M/XM/IT/.mid
// переводят файл. Движок работает с ним, не зная формата; различия
// форматов выражены данными (quirks, flow_mode), а не ветками кода.
//
// Структура целиком (массивы Instrument и SampleDescriptor, keymap,
// огибающие) живёт в резидентной арене. PCM сюда не входит: SampleDescriptor
// хранит смещение в файле и параметры, данные доставляет загрузчик
// сэмплов.
// Паттерны - сжатыми блоками в PSRAM.

#include <cstdint>

#include "util/hex.h"

#include "core/config.h"
#include "core/model/effect.h"
#include "core/model/delay_config.h"
#include "core/model/instrument.h"
#include "core/model/quirks.h"

namespace soundsinth::model {

// Стандарт .mid: какой сброс в файле; Plain - сброса нет.
enum class MidiStandard : uint8_t { Plain, Gm, Gm2, Gs, Xg, Count };
// Что из расширений .mid ушло в звук, а не просто встретилось в файле.
enum MidiUse : uint8_t {
    kMidiReverb = 1 << 0, // посыл реверберации
    kMidiChorus = 1 << 1, // посыл хоруса
    kMidiFilter = 1 << 2, // фильтр канала: CC74, CC71, NRPN
    kMidiBanks  = 1 << 3, // вариации: звук не из банка 0, и в банке он есть
    kMidiSfx    = 1 << 4, // звуковые эффекты XG, банк 64
    kMidiGlide  = 1 << 5, // портаменто
    kMidiDelay  = 1 << 6, // посыл эха
};
inline constexpr uint32_t kMidiUses = 7;

// Специальные значения PatternCell::note (вместо номера ноты 0..119).
inline constexpr uint8_t kNoteNone = 0xffu;
inline constexpr uint8_t kNoteOff = 0xfeu; // отпускание ноты (XM нота 97, IT "===", S3M "^^"): с огибающей громкости - release, без неё - остановка голоса
inline constexpr uint8_t kNoteFade = 0xfdu; // IT note fade ("~~~")
inline constexpr uint8_t kNoteCut  = 0xfcu; // мгновенная остановка голоса без release и fadeout

// Нота запускает голос и требует сэмпла; специальные значения выше - нет.
static_assert(kNoteCut < kNoteFade && kNoteFade < kNoteOff && kNoteOff < kNoteNone, "special note values start at kNoteCut");
inline constexpr bool note_is_real(uint8_t note) {
    return note < kNoteCut;
}

// Номер инструмента первым: 16 бит без дырки выравнивания, ячейка 8 байт.
struct PatternCell {
    uint16_t instrument = 0; // 0 - нет инструмента, иначе 1-based индекс в Song::instruments
    uint8_t note        = kNoteNone;
    VolumeColumnCommand volume;
    EffectCommand effect;
};
static_assert(sizeof(PatternCell) == 8, "PatternCell: 8 bytes, the instrument number is 16-bit");

// Ячейка с данными: нота, инструмент, колонка громкости или эффект. По полям,
// не по 8 байтам: байт 7 - выравнивание, read_row его не пишет.
inline bool cell_is_active(const PatternCell& c) {
    return c.note != kNoteNone || c.instrument != 0 || c.volume.type != VolumeColumnType::None || c.effect.type != Effect::None;
}

// Скорость и темп по умолчанию (тиков на строку, BPM) и нижний предел
// темпа: Set Tempo меньше 32 - это Set Speed у MOD/XM и слайд темпа у S3M/IT.
inline constexpr uint8_t kDefaultSpeed  = 6;
inline constexpr uint16_t kDefaultTempo = 125;
inline constexpr uint16_t kMinTempo     = 32;

// Предел каналов паттерна: маска строки у PatternPacker и PatternReader -
// 64 бита. У форматов пределы свои (IT - 6-битный номер канала, S3M - 32),
// не больше этого - static_assert в каждом загрузчике.
inline constexpr uint8_t kMaxPatternChannels = 64;
static_assert(kMaxPatternChannels == SOUNDSINTH_MAX_CHANNELS, "channel tables of Song are sized by SOUNDSINTH_MAX_CHANNELS");

// Делений шкалы среза фильтра на октаву (Song::filter_units_per_octave).
inline constexpr uint8_t kFilterUnitsIt         = 24;
inline constexpr uint8_t kFilterUnitsItExtended = 20;
inline constexpr uint8_t kFilterUnitsMid        = 16;

// Предел строк паттерна: XM и IT - до 256, MOD и S3M - 64, .mid - 128.
// XM и IT отвергают больше; у MOD и S3M строк всегда 64, у .mid - 128,
// кроме последнего паттерна.
inline constexpr uint16_t kMaxPatternRows = 256;

// Паттерн лежит в PSRAM сжатым блоком (маска, таблица смещений, словарь
// ячеек); psram_offset - смещение от начала блока трека в PSRAM. Движок
// читает по строке.
struct Pattern {
    uint16_t row_count                       = 0;
    uint8_t channel_count                    = 0;
    static constexpr uint32_t kInvalidOffset = 0xffffffffu;
    uint32_t psram_offset                    = kInvalidOffset; // невалиден, пока упаковщик не записал паттерн
};
static_assert(sizeof(Pattern) == 8, "Pattern: 8 bytes");

enum class FrequencyModel : uint8_t { Amiga, Linear };

// Специальные значения Song::order[i], аналог маркеров S3M/IT 0xFE/0xFF.
// У MOD/XM таких маркеров нет, представление общее для всех форматов.
inline constexpr uint16_t kOrderEnd  = 0xffffu; // конец списка воспроизведения
inline constexpr uint16_t kOrderSkip = 0xfffeu; // пропустить позицию (не паттерн, не воспроизводится)

// Посылы канала паттерна в общие ревербератор, хорус и эхо, 0..127.
struct ChannelSends {
    uint8_t reverb = 0;
    uint8_t chorus = 0;
    uint8_t delay  = 0;
};

struct Song {
    // Времена огибающих и затухания заданы в реальном времени (.mid): загрузчик
    // перевёл миллисекунды банка в тики по default_tempo, и при смене темпа
    // движок продвигает их на default_tempo / текущий темп тика за тик, чтобы
    // атака и релиз не растягивались вместе с темпом. У трекеров - false:
    // огибающие там в тиках самого трека, как у оригинальных трекеров.
    bool envelopes_in_real_time = false;

    // Нужен ли треку общий ревербератор. Ставит только загрузчик MIDI: у
    // трекерных форматов посылов нет, и при false движок не трогает ни шину,
    // ни ревербератор.
    bool reverb_enabled = false;
    // То же для общего хоруса (посыл CC93).
    bool chorus_enabled = false;
    // И для эха. Линия - kDelayLineLen отсчётов в PSRAM; у живого входа
    // появляется по ходу игры, до неё эхо молчит.
    bool delay_enabled  = false;
    int16_t* delay_line = nullptr;
    DelayConfig delay;

    // Лимитер на выходе шины. Сейчас не ставит никто: у .mid перегруз мягко
    // насыщается (soft_clip_enabled), уровень трекеров задан файлом.
    bool limiter_enabled = false;

    // Мягкое насыщение на выходе шины вместо жёсткой обрезки
    // (MixBus::set_soft_clip). Ставит только загрузчик MIDI: у трекерных
    // форматов перегруз обрезается, как у эталонных плееров.
    bool soft_clip_enabled = false;

    // Не давать срезу фильтра опускаться ниже основного тона играемой ноты.
    // Ставит только загрузчик MIDI.
    //
    // Срез в SF2 задан абсолютной частотой на весь диапазон инструмента, а
    // keymap покрывает всю клавиатуру: на верхних октавах такой срез глушит
    // саму ноту. Это key tracking фильтра; генератора для него в SF2 нет,
    // поэтому делается на воспроизведении. Срез только поднимается.
    bool filter_follows_note = false;

    // Делений шкалы среза на октаву U: срез 110 * 2^(0.25 + cutoff/U) Гц.
    //   kFilterUnitsIt (24) - IT, 131 Гц..5.1 кГц;
    //   kFilterUnitsItExtended (20) - IT с флагом extendedFilterRange (0x1000),
    //        до ~10 кГц;
    //   kFilterUnitsMid (16) - .mid, до 20 кГц: огибающие пэдов SGM раскрывают
    //        срез до 8.3 кГц.
    uint8_t filter_units_per_octave = kFilterUnitsIt;

    // Фильтр с откликом SF2 (биквад ФНЧ RBJ, filter_compute sf2_response)
    // вместо фильтра IT. Ставит только загрузчик MIDI.
    bool filter_sf2_response = false;

    // Классы параметрических MIDI-макросов SF0..SFF (IT): Zxx с параметром
    // < 0x80 ставит срез (текст F0F000z) или резонанс (F0F001z) канала,
    // прочие макросы не исполняются. Заполняет только загрузчик IT;
    // умолчание Impulse Tracker - SF0 срез, остальные пусто. Фиксированные
    // макросы (Zxx >= 0x80) сюда не попадают: их загрузчик разбирает прямо
    // в SetFilterCutoff/SetFilterResonance.
    enum class FilterMacro : uint8_t { None = 0, Cutoff = 1, Resonance = 2 };
    FilterMacro sfx_macro[16] = {};

    // Конструктор только ради channel_pan и channel_volume: у массива нет
    // инициализатора, заполняющего все элементы одним ненулевым значением.
    Song() {
        for (auto& p : channel_pan) {
            p = kPanCenter;
        }
        for (auto& v : channel_volume) {
            v = kVolumeMax;
        }
    }

    // --- Общее ---
    char title[32] = {}; // с запасом под самый длинный заголовок (S3M: 28 символов + '\0')
    // Для хоста (метаданные трека): чем сделан файл, без '\0' на полной
    // длине; у MOD - метка на 1080, у .mid пусто.
    char program[20] = {};
    // Заголовок .mid для хоста: дорожек, PPQN (0 у SMPTE), начальный темп BPM.
    uint16_t midi_header[3] = {};
    // Для хоста: стандарт .mid по сбросу в файле, разряды MidiUse и банк -
    // имя из заголовка (kMidiBankName, до нуля) и не с карты ли он.
    static constexpr uint32_t kMidiBankName = 28;
    const char* midi_bank                   = nullptr;
    bool midi_bank_external                 = false;
    MidiStandard midi_standard              = MidiStandard::Plain;
    uint8_t midi_used                       = 0;
    uint8_t channel_count                   = 4;
    uint16_t default_speed                  = kDefaultSpeed; // тиков на строку
    uint16_t default_tempo                  = kDefaultTempo; // BPM
    // 0..128 (шкала IT). MOD - всегда 128; S3M - GlobalVolume заголовка (0..64)
    // * 2; XM/IT - свои поля, приведённые загрузчиком.
    uint8_t default_global_volume = kGlobalVolumeMax;
    // Режим сведения по тому, чем сделан файл, как у OpenMPT. Original
    // (ModPlug Tracker): сверх Compatible ослабление по числу каналов и выход
    // на 3 бита тише - в 1.5 раза на паре каналов, в 2.94 на 31; без него
    // bz_ult9.it и 034djzjack громче эталона в 1.9-2.9 раза.
    enum class MixLevels : uint8_t { Compatible = 0, Original = 1 };
    MixLevels mix_levels = MixLevels::Compatible;

    // Строки от источника, а не из PSRAM: у .mid их делает конвертер по ходу
    // игры. Дескрипторы паттернов (8 байт) остаются, по ним идёт позиция.
    // nullptr - строки из PSRAM. Зовётся из тика: строки по порядку, назад -
    // только перемоткой.
    using RowFetch     = void (*)(uint16_t pattern_idx, uint16_t row, PatternCell* out, uint8_t channels);
    RowFetch row_fetch = nullptr;
    // Посылы каналов паттерна на текущую строку: ведёт источник строк (.mid),
    // колонку эффекта они не занимают. nullptr - посылов нет.
    const ChannelSends* channel_sends = nullptr;

    // Закон панорамирования. Linear - сумма усилений 1 (IT, MOD, S3M).
    // Ft2Sqrt - сумма квадратов 1, вправо до конца не доводит, слева 1/16,
    // как FT2 (XM; с Linear XM в 1.43 раза тише эталона). Sqrt - постоянная
    // мощность без квирка: у .mid половины стереопары SF2 - жёстко влево и
    // вправо.
    enum class PanLaw : uint8_t { Linear = 0, Ft2Sqrt = 1, Sqrt = 2 };
    PanLaw pan_law = PanLaw::Linear;

    // Предусиление сэмплов (sample pre-amp, mixing volume), 0..128:
    // статический множитель на все каналы, эффектами не меняется. Автор
    // задаёт его, чтобы плотный многоканальный микс не клипал. IT - mv
    // заголовка, S3M - masterVolume без бита стерео. У MOD и XM поля нет,
    // значение считает загрузчик по правилам OpenMPT (MOD: 256/каналов в
    // пределах 32..128, XM: 48).
    uint8_t sample_preamp = 128;

    // Отсчётов доезда громкости; 0 - SOUNDSINTH_VOLUME_RAMP_SAMPLES (трекеры:
    // 5 мс смазали бы быстрое тремоло). У .mid огибающая считается раз в тик, и
    // за 1 мс на басу Blues2.mid остаётся ступень 58.8 дБ (5 мс - 23.7, эталон
    // 28.2). Предел 255: счётчик доезда - байт, больше движок прижимает.
    uint16_t volume_ramp_samples   = 0;
    FrequencyModel frequency_model = FrequencyModel::Amiga;

    // Начальная панорама канала, 0..64, 32 - центр (шкала ChannelState::pan).
    // IT: таблица ChnPan[64] заголовка по смещению 0x40. S3M: аппаратная
    // L/R-разводка по типу канала у стерео-файлов, поверх - таблица
    // панорамы каналов (usePanningTable). MOD: поля нет, разводка
    // Paula LRRL - квирк kQuirkModHardwarePanning. XM: поля на уровне песни
    // нет, только default_panning сэмпла. Умолчание 32.
    uint8_t channel_pan[SOUNDSINTH_MAX_CHANNELS];
    // Начальная громкость канала 0..64 (эффекты Mxx/Nxy меняют её дальше).
    // IT: таблица ChnVol[64] заголовка по смещению 0x80. У остальных
    // форматов поля нет, 64.
    uint8_t channel_volume[SOUNDSINTH_MAX_CHANNELS];
    // Выключенные каналы, бит на канал: IT - бит 0x80 в ChnPan; S3M не из ST3 -
    // бит 0x80 байта канала (у ST3 ячейки такого канала не хранятся). Эффекты
    // канала идут, голос не запускается, как у OpenMPT. 0 - все каналы звучат.
    uint64_t channel_muted = 0;
    // Каналы в surround с начала трека, бит на канал (IT: ChnPan 100), как S91.
    uint64_t channel_surround = 0;

    // --- Order list ---
    // В арене, ровно order_count элементов; значения - индекс в Song::patterns
    // или kOrderEnd/kOrderSkip.
    const uint16_t* order     = nullptr;
    uint16_t order_count      = 0;
    uint16_t restart_position = 0; // индекс в order, куда переходить после kOrderEnd

    // --- Паттерны ---
    Pattern* patterns      = nullptr; // в арене, ровно pattern_count элементов
    uint16_t pattern_count = 0;

    // --- Сэмплы: общий плоский список на Song, не вложенный в Instrument
    // (KeymapRange::sample_index указывает сюда). У IT сэмплы - отдельный
    // список в файле; у XM сэмплы инструмента - непрерывный диапазон здесь. У
    // MOD/S3M (инструмент == сэмпл) instrument_count == sample_count и
    // default_sample_index у Instrument[i] равен i. ---
    SampleDescriptor* samples = nullptr; // в арене, ровно sample_count элементов
    uint16_t sample_count     = 0;
    // Уровень чипа AdLib, 48 - как сэмплы при предусилении 48.
    uint8_t opl_volume = 0;
    // Тембры инструментов AdLib по номеру сэмпла (SampleEncoding::Opl);
    // nullptr - таких в песне нет.
    const OplPatch* opl_patches = nullptr;

    // Обычные петли сэмплов с петлёй удержания (IT, SampleDescriptor::sus_loop):
    // в loop_* дескриптора лежит петля удержания, сюда загрузчик кладёт то,
    // на что голос переводится после Note-Off. Координаты той же шкалы, что
    // loop_* (после прореживания и разворота). loop_enabled == false -
    // обычной петли нет, после отпускания сэмпл играет до конца.
    struct SusRelease {
        uint16_t sample_index = 0;
        bool loop_enabled     = false;
        uint32_t loop_start   = 0;
        uint32_t loop_end     = 0;
    };
    SusRelease* sus_release    = nullptr; // в арене, ровно sus_release_count элементов
    uint16_t sus_release_count = 0;
    // Запись сэмпла sample_index; nullptr - записи нет. Записей единицы на
    // песню, поиск линейный.
    const SusRelease* sus_release_find(uint16_t sample_index) const {
        for (uint16_t k = 0; k < sus_release_count; ++k) {
            if (sus_release[k].sample_index == sample_index) return &sus_release[k];
        }
        return nullptr;
    }
    // Координаты обычной петли двигаются вместе с loop_* при прореживании и развороте.
    SusRelease* sus_release_find(uint16_t sample_index) { return const_cast<SusRelease*>(static_cast<const Song*>(this)->sus_release_find(sample_index)); }

    // --- Инструменты ---
    Instrument* instruments   = nullptr; // в арене, ровно instrument_count элементов
    uint16_t instrument_count = 0;
    // Версия формата из файла, цифрами BCD: XM - версия заголовка (0x0104),
    // IT - cmwt, .mid - формат SMF; у MOD и S3M версии нет - 0. Место - дыра
    // выравнивания перед quirks.
    uint16_t format_version = 0;

    // --- Квирки воспроизведения: выставляет загрузчик один раз по
    // сигнатуре и версии трекера, движок версию не определяет ---
    QuirkFlags quirks       = 0;
    FlowModeFlags flow_mode = 0;
};
// Размеры считаны под 32-битный указатель платы; 32-битная сборка для ПК
// обязана давать те же числа, иначе её замеры арены врут.
static_assert(sizeof(void*) != 4 || sizeof(Song) == 352, "Song: 352 bytes with a 32-bit pointer");

// Версия нибблами через точку, с пробелом впереди (0x214 -> " 2.14"), в out
// не короче 6 байт; число записанных символов.
inline uint32_t format_bcd_version(uint16_t version, char* out) {
    uint32_t k = 0;
    out[k++]   = ' ';
    if (version >> 12) out[k++] = util::hex_digit(version >> 12);
    out[k++] = util::hex_digit(version >> 8);
    out[k++] = '.';
    out[k++] = util::hex_digit(version >> 4);
    out[k++] = util::hex_digit(version);
    return k;
}

// Song::program: name и версия нибблами через точку (0x214 -> "2.14"), 0 -
// без версии. Хвост name после len и пробелы в конце отбрасываются.
inline void set_program(Song& song, const char* name, uint32_t len, uint16_t version = 0) {
    constexpr uint32_t kMax = sizeof(song.program);
    uint32_t n              = 0;
    for (; n < len && n < kMax && name[n] != '\0'; ++n) {
        song.program[n] = name[n];
    }
    while (n > 0 && song.program[n - 1] == ' ') {
        --n;
    }
    if (version != 0) {
        char v[6];
        const uint32_t k = format_bcd_version(version, v);
        for (uint32_t i = 0; i < k && n < kMax; ++i) {
            song.program[n++] = v[i];
        }
    }
    for (; n < kMax; ++n) {
        song.program[n] = '\0';
    }
}

// Канал выключен в заголовке файла (Song::channel_muted).
inline bool channel_is_muted(const Song& song, uint8_t ch) {
    return ((song.channel_muted >> ch) & 1u) != 0;
}

// (инструмент 1-based, нота) -> индекс в Song::samples и нота для питча.
// out_note обычно равна сыгранной, у IT-инструментов с перепривязкой
// клавиш отличается (KeymapRange::note_offset, kKeymapFixedNote). Диапазоны
// отсортированы и покрывают [0,120): линейный поиск последнего с началом <= note;
// диапазонов до 80, вызов раз на Note-Trigger.
//
// Здесь, а не в движке: тем же правилом предзагрузка выбирает сэмплы.
//
// Почему не нашлось: Unmapped - инструменту нечего дать на эту ноту (нет
// инструмента, нота вне keymap, kNoSample); OutOfRange - сэмпл назван, но
// индекс за пределами песни. Форматы реагируют по-разному
// (kQuirkCutOnUnmappedNote, kQuirkCutOnEmptySample).
enum class SampleLookup : uint8_t { Found, Unmapped, OutOfRange };

inline SampleLookup resolve_sample_index(const Song& song, uint16_t instrument_1based, uint8_t note, uint16_t* out_index, uint8_t* out_note) {
    if (instrument_1based == 0 || instrument_1based > song.instrument_count) return SampleLookup::Unmapped;
    const Instrument& ins = song.instruments[instrument_1based - 1];
    uint16_t idx          = ins.default_sample_index;
    uint8_t resolved_note = note;
    if (ins.note_to_sample_ranges != nullptr && note <= kNoteMax) {
        // Последний диапазон со start <= note двоичным поиском: диапазоны
        // по возрастанию start (у банка .mid их до 255).
        uint32_t lo = 0, hi = ins.note_to_sample_range_count; // первый со start > note
        while (lo < hi) {
            const uint32_t mid = (lo + hi) / 2u;
            if (keymap_range_start(ins.note_to_sample_ranges[mid]) > note) {
                hi = mid;
            } else {
                lo = mid + 1u;
            }
        }
        const KeymapRange* const range = lo != 0 ? &ins.note_to_sample_ranges[lo - 1u] : nullptr;
        if (range != nullptr) {
            idx           = range->sample_index;
            resolved_note = keymap_range_note(*range, note);
        }
    }
    if (idx == kNoSample) return SampleLookup::Unmapped; // размечено как "сэмпла нет"
    if (idx >= song.sample_count) return SampleLookup::OutOfRange;
    *out_index = idx;
    *out_note  = resolved_note;
    return SampleLookup::Found;
}

} // namespace soundsinth::model
