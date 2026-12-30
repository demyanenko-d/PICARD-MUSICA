// SPDX-License-Identifier: MIT
#include "core/tracker/s3m.h"

#include <algorithm>
#include <cstring>

#include "platform/compiler.h"
#include "util/le_bytes.h"

#include "core/tracker/load_stats.h"
#include "core/tracker/effect_decode.h"
#include "core/codec/loop_unroll.h"
#include "core/tracker/pack_file_pcm.h"
#include "core/tracker/pattern_pack.h"
#include "core/tracker/binary_reader.h"
#include "core/codec/pattern_packer.h"

namespace soundsinth::tracker::s3m {

namespace {

using model::Effect;
using model::EffectCommand;
using model::Instrument;
using model::kGlobalVolumeMax;
using model::kPanCenter;
using model::kVolumeMax;
using model::Pattern;
using model::PatternCell;
using model::SampleDescriptor;
using model::SampleEncoding;
using model::Song;
using model::VolumeColumnType;

// Заголовок песни (S3MFileHeader), 96 байт.
constexpr uint32_t kTitleBytes            = 28;
constexpr uint32_t kOrdNumOffset          = 0x20;
constexpr uint32_t kSmpNumOffset          = 0x22;
constexpr uint32_t kPatNumOffset          = 0x24;
constexpr uint32_t kFlagsOffset           = 0x26;
constexpr uint32_t kCwtvOffset            = 0x28;
constexpr uint32_t kFfiOffset             = 0x2a; // 1 - сэмплы знаковые, 2 - беззнаковые
constexpr uint32_t kMagicOffset           = 0x2c; // "SCRM"
constexpr uint32_t kGlobalVolOffset       = 0x30;
constexpr uint32_t kSpeedOffset           = 0x31;
constexpr uint32_t kTempoOffset           = 0x32;
constexpr uint32_t kMasterVolumeOffset    = 0x33; // mixing volume и бит стерео
constexpr uint32_t kUltraClicksOffset     = 0x34;
constexpr uint32_t kUsePanningTableOffset = 0x35;
constexpr uint32_t kReserved2Offset       = 0x36; // у OpenMPT и Schism - продолжение версии
constexpr uint32_t kSpecialOffset         = 0x3e;
constexpr uint32_t kChannelsOffset        = 0x40; // channels[32]
constexpr uint32_t kOrderTableOffset      = 0x60; // order, сразу за заголовком
constexpr uint32_t kHeaderChannels        = 32;
constexpr uint32_t kParagraphBytes        = 16; // единица парапоинтеров

constexpr uint16_t kTrackerMask          = 0xf000u;
constexpr uint16_t kTrackerScreamTracker = 0x1000u;
constexpr uint16_t kCwtvSt300            = 0x1300u; // Scream Tracker 3.00: адресов GUS ещё не писал
constexpr uint16_t kCwtvSt301            = 0x1301u;
constexpr uint16_t kFlagAmigaLimits      = 0x10u;
constexpr uint16_t kFlagFastVolSlides    = 0x40u;
constexpr uint8_t kMasterVolumeStereo    = 0x80u;
constexpr uint8_t kPanningTablePresent   = 0xfcu; // usePanningTable
constexpr uint8_t kChannelUnused         = 0xffu;
constexpr uint8_t kChannelDisabled       = 0x80u;
constexpr uint8_t kChannelTypeMask       = 0x7fu;
constexpr uint8_t kChannelRight          = 0x08u; // тип 8..15 - правые PCM-каналы

// Заголовок сэмпла (S3MSampleHeader), 80 байт.
constexpr uint32_t kSampleHeaderBytes       = 80;
constexpr uint32_t kSampleTypeOffset        = 0;  // 1 - PCM, 2.. - AdLib
constexpr uint32_t kSampleDataPointerOffset = 13; // 3 байта: старший, младший, средний
constexpr uint32_t kSampleLengthOffset      = 16;
constexpr uint32_t kSampleLoopStartOffset   = 20;
constexpr uint32_t kSampleLoopEndOffset     = 24;
constexpr uint32_t kSampleVolumeOffset      = 28;
constexpr uint32_t kSamplePackOffset        = 30;
constexpr uint8_t kPackAdpcm                = 4;
constexpr uint32_t kSampleFlagsOffset       = 31;
constexpr uint32_t kSampleC5SpeedOffset     = 32;
constexpr uint32_t kSampleGusAddressOffset  = 40; // адрес в памяти GUS, пишет ST3
constexpr uint8_t kSampleTypePcm            = 1;
constexpr uint8_t kSampleTypeAdlib          = 2;  // мелодический; ударные 3..7 не играют
constexpr uint32_t kSampleOplOffset         = 16; // D00..D0B - регистры OPL
constexpr uint8_t kSampleLoop               = 0x01u;
constexpr uint8_t kSampleStereo             = 0x02u;
constexpr uint8_t kSample16Bit              = 0x04u;

// Маркер ячейки упакованного паттерна.
constexpr uint8_t kCellChannelMask    = 0x1fu;
constexpr uint8_t kCommandS           = static_cast<uint8_t>('S' - '@');
constexpr uint8_t kCommandT           = static_cast<uint8_t>('T' - '@');
constexpr uint8_t kCellNoteInstrument = 0x20u;
constexpr uint8_t kCellVolume         = 0x40u;
constexpr uint8_t kCellEffect         = 0x80u;

constexpr uint32_t kRowsPerPattern = 64;
constexpr uint8_t kMaxChannels     = 32; // предел формата: 5-битный номер канала в маркере ячейки
static_assert(kMaxChannels == kHeaderChannels, "the cell channel number is within channels[32]");
static_assert(kMaxChannels <= model::kMaxPatternChannels, "the packer row mask is 64 channels");

using util::le16;

using util::le32;

// Смещение данных сэмпла в байтах: 24-битный номер параграфа, байты в
// порядке старший, младший, средний (сверено с OpenMPT).
uint32_t sample_data_offset(const uint8_t* sample_header) {
    const uint8_t* dp = sample_header + kSampleDataPointerOffset;
    return ((static_cast<uint32_t>(dp[0]) << 16) | (static_cast<uint32_t>(dp[2]) << 8) | dp[1]) * kParagraphBytes;
}

// Буквенная команда S3M (1='A'..26='Z') -> EffectCommand: общий разбор S3M/IT,
// кроме Cxx и Vxx.
void decode_effect(uint8_t command, uint8_t param, EffectCommand& out) {
    switch (command + '@') {
        case 'C': {
            // Pattern Break: параметр BCD, как у MOD Dxx; OpenMPT делает так же
            // для файлов не из IT.
            const uint8_t row = static_cast<uint8_t>((param >> 4) * 10 + (param & 0x0fu));
            out.type          = Effect::PatternBreak;
            out.param         = (row > 63) ? 0 : row;
            break;
        }
        // Vxx/Wxy в S3M - шкала 0..64 (как GlobalVolume заголовка), а
        // PlayState::global_volume - 0..128 (как IT): Vxx умножается на 2
        // здесь, при загрузке; Wxy - как есть, шаг вдвое берёт диспетчер
        // (ниблы x2 в байт не влезают).
        case 'V':
            out.type  = Effect::SetGlobalVolume;
            out.param = static_cast<uint8_t>(param > kVolumeMax ? kGlobalVolumeMax : param * 2);
            break;
        default:
            decode_st3_effect(command, param, out);
            break;
    }
}

// Нота S3M: октава в старшем нибле, полутон в младшем; 0xFE - Note-Off,
// 0xF0..0xFD - не ноты, пропускаются (инструмент остаётся).
uint8_t decode_note(uint8_t note_raw) {
    if (note_raw == 0xfe) return model::kNoteOff;
    if (note_raw >= 0xf0) return model::kNoteNone;
    return static_cast<uint8_t>((note_raw >> 4) * 12 + (note_raw & 0x0fu));
}

// Одна упакованная строка: записи до байта 0x00. Канал >= channel_count в
// потоке возможен: байты читаются, ячейка не сохраняется; так же у
// выключенного канала ST3 (dropped_channels). false - файл оборвался.
// Отдельной функцией во флеше: встроенная растит s3m::load на 398 байт.
// Память параметров канала в пределах паттерна, как у OpenMPT: S00 берёт
// последний ненулевой параметр любого эффекта (shared) или прошлый Sxy, T00 -
// прошлый Txx. Память прочих эффектов ведёт диспетчер, но после Cxx, Vxx и Sxy
// байт файла знает только загрузчик: их нули заменяются здесь.
struct ParamMemory {
    bool shared       = false; // kQuirkS3mSharedEffectMemory
    uint32_t recoded  = 0;     // каналы, где последним был Cxx, Vxx или Sxy
    uint8_t any[32]   = {};
    uint8_t tempo[32] = {};
};

constexpr uint32_t command_bit(char letter) {
    return 1u << (letter - '@');
}
constexpr uint32_t kSharedCommands = command_bit('D') | command_bit('E') | command_bit('F') | command_bit('I') | command_bit('J') | command_bit('K') |
                                     command_bit('L') | command_bit('Q') | command_bit('R');
constexpr uint32_t kRecodedCommands = command_bit('C') | command_bit('V') | command_bit('S');

SOUNDSINTH_NOINLINE bool read_packed_row(BinaryReader& r, uint8_t channel_count, uint32_t dropped_channels, ParamMemory& memo, PatternCell* cells) {
    for (uint32_t ch = 0; ch < channel_count; ++ch) {
        cells[ch] = PatternCell{};
    }
    for (;;) {
        const uint8_t info = r.u8();
        if (!r.ok()) return false;
        if (info == 0x00) return true;
        const uint8_t channel = info & kCellChannelMask;

        PatternCell cell;
        if (info & kCellNoteInstrument) {
            cell.note       = decode_note(r.u8());
            cell.instrument = r.u8();
        }
        if (info & kCellVolume) {
            const uint8_t vol = r.u8();
            // 128..192 - панорама 0..64: так пишут ModPlug, OpenMPT и Schism (ST3
            // таких значений не пишет). Остальное - громкость до 64.
            if (vol >= 128 && vol <= 192) {
                cell.volume.type  = VolumeColumnType::SetPanning;
                cell.volume.param = static_cast<uint8_t>(vol - 128);
            } else {
                cell.volume.type  = VolumeColumnType::SetVolume;
                cell.volume.param = (vol > kVolumeMax) ? kVolumeMax : vol;
            }
        }
        if (info & kCellEffect) {
            const uint8_t command = r.u8();
            uint8_t param         = r.u8();
            const uint32_t bit    = command < 32u ? 1u << command : 0u;
            if (param == 0 && (command == kCommandS || (memo.shared && (bit & kSharedCommands) != 0 && ((memo.recoded >> channel) & 1u) != 0))) {
                param = memo.any[channel];
            }
            if (command == kCommandT) {
                if (param == 0) {
                    param = memo.tempo[channel];
                } else {
                    memo.tempo[channel] = param;
                }
            }
            if (param != 0 && (memo.shared || command == kCommandS)) {
                memo.any[channel] = param;
                memo.recoded      = (memo.recoded & ~(1u << channel)) | ((bit & kRecodedCommands) != 0 ? 1u << channel : 0u);
            }
            decode_effect(command, param, cell.effect);
        }
        if (!r.ok()) return false;
        if (channel < channel_count && ((dropped_channels >> channel) & 1u) == 0) {
            cells[channel] = cell;
        }
    }
}

// Панорама каналов по байтам channels[] заголовка и таблице панорамы.
void set_channel_panning(const uint8_t* channels_raw, uint8_t channel_count, bool is_stereo, bool genuine_st3, const uint8_t* panning_table, Song& out) {
    // Аппаратная L/R-разводка по типу канала: 8..15 - правые каналы
    // классической PCM-разводки ScreamTracker, 0..7 - левые. Только у
    // стерео-файлов: моно-файл ST3 сводит в моно. Значения - 0x33/0xCC у
    // OpenMPT (шкала 0..256) в нашей 0..64 с округлением.
    if (is_stereo) {
        constexpr uint8_t kHardwarePanLeft  = 13;
        constexpr uint8_t kHardwarePanRight = 51;
        for (uint32_t i = 0; i < channel_count; ++i) {
            if (channels_raw[i] == kChannelUnused) continue;
            const uint8_t ctype = channels_raw[i] & kChannelTypeMask;
            out.channel_pan[i]  = (ctype & kChannelRight) ? kHardwarePanRight : kHardwarePanLeft;
        }
    }
    // Каналы AdLib (тип 16..29) - в центр, как у OpenMPT.
    bool adlib[kHeaderChannels] = {};
    for (uint32_t i = 0; i < channel_count; ++i) {
        const uint8_t ctype = channels_raw[i] & kChannelTypeMask;
        if (channels_raw[i] != kChannelUnused && ctype >= 16 && ctype <= 29) {
            out.channel_pan[i] = kPanCenter;
            adlib[i]           = true;
        }
    }
    // Таблица поверх разводки, и у моно-файла тоже: бит 0x20 - панорама задана,
    // младшие 4 бита - 0..15 во всю шкалу. У настоящего ST3 не на
    // AdLib-каналах. Шкала OpenMPT 0..256 - в нашу 0..64 с округлением, как у
    // аппаратной разводки.
    for (uint32_t i = 0; i < channel_count; ++i) {
        if ((panning_table[i] & 0x20u) == 0 || (genuine_st3 && adlib[i])) continue;
        const uint32_t pan256 = ((panning_table[i] & 0x0fu) * 256u + 8u) / 15u;
        out.channel_pan[i]    = static_cast<uint8_t>((pan256 + 2u) / 4u);
    }
}

} // namespace

bool load(io::ByteSource src, memory::TrackMemory& mem, Song& out, const char** reason_out, bool metadata_only) {
    auto fail = [&](const char* msg) {
        if (reason_out) *reason_out = msg;
        memory::scratch_release_all(mem.scratch); // при отказе буфер сценария возвращается арене
        return false;
    };

    g_tracker_load_stats = TrackerLoadStats{};
    BinaryReader r(src);
    const uint32_t file_size = r.size();

    // Заголовок одним чтением, поля - по смещениям, как S3MFileHeader у OpenMPT.
    uint8_t hdr[kOrderTableOffset];
    r.bytes(hdr, sizeof(hdr));
    if (!r.ok()) return fail("file too small (no S3M header)");
    if (std::memcmp(hdr + kMagicOffset, "SCRM", 4) != 0) return fail("no SCRM signature");
    std::memcpy(out.title, hdr, kTitleBytes);

    const uint16_t order_count  = le16(hdr + kOrdNumOffset);
    const uint16_t sample_count = le16(hdr + kSmpNumOffset);
    // Паттернов не больше 255, как у OpenMPT: у битых шапок там мусор.
    const uint16_t pattern_count    = std::min<uint16_t>(le16(hdr + kPatNumOffset), 255);
    const uint16_t header_flags     = le16(hdr + kFlagsOffset);
    const uint16_t cwtv             = le16(hdr + kCwtvOffset); // трекер и версия, старший нибл 1 - Scream Tracker
    const uint16_t ffi              = le16(hdr + kFfiOffset);
    const uint8_t global_vol_raw    = hdr[kGlobalVolOffset];
    const uint8_t speed_raw         = hdr[kSpeedOffset];
    const uint8_t tempo_raw         = hdr[kTempoOffset];
    const uint8_t master_volume_raw = hdr[kMasterVolumeOffset];
    const uint8_t ultra_clicks      = hdr[kUltraClicksOffset];
    const uint8_t use_panning_table = hdr[kUsePanningTableOffset]; // за парапоинтерами таблица панорамы каналов
    const uint16_t reserved2        = le16(hdr + kReserved2Offset);
    const uint16_t special          = le16(hdr + kSpecialOffset);
    const uint8_t* channels_raw     = hdr + kChannelsOffset;

    uint8_t channel_count = 1;
    for (uint32_t i = 0; i < kHeaderChannels; ++i) {
        if (channels_raw[i] != kChannelUnused) channel_count = static_cast<uint8_t>(i + 1);
    }
    // Выключенный канал: ST3 его ячейки не хранит, даже Axx/Bxx/Cxx; у других
    // трекеров (cwtv не 0x1xxx) эффекты идут, звука нет, как у OpenMPT.
    // ModPlug с cwtv 0x1320 идёт как ST3. Ноты в выключенных каналах - у 42 из
    // 8455 проверенных S3M, у 41 из них ST3.
    const bool st3            = (cwtv & kTrackerMask) == kTrackerScreamTracker;
    uint32_t dropped_channels = 0;
    for (uint32_t i = 0; i < channel_count; ++i) {
        if (channels_raw[i] == kChannelUnused || (channels_raw[i] & kChannelDisabled) == 0) continue;
        if (st3) {
            dropped_channels |= static_cast<uint32_t>(1) << i;
        } else {
            out.channel_muted |= static_cast<uint64_t>(1) << i;
        }
    }

    // Резидентные записи - до таблиц: таблицы читаются прямо в них. Order -
    // байтами в начало своего массива, парапоинтер сэмпла - в
    // SampleDescriptor::file_offset, паттерна - в Pattern::psram_offset; разбор
    // записи забирает его и ставит своё. Копии таблиц нет, число записей
    // ограничивает резидентная арена, а не шапка файла.
    uint16_t* order = nullptr;
    if (order_count > 0) {
        order = memory::arena_new<uint16_t>(mem.resident, order_count);
        if (!order) return fail("resident memory overflowed (order)");
    }
    Pattern* patterns = nullptr;
    if (pattern_count > 0) {
        patterns = memory::arena_new<Pattern>(mem.resident, pattern_count);
        if (!patterns) return fail("resident memory overflowed (patterns)");
    }
    SampleDescriptor* samples = nullptr;
    Instrument* instruments   = nullptr;
    if (sample_count > 0) {
        samples = memory::psram_resident_init<SampleDescriptor>(mem.psram, sample_count);
        if (!samples) return fail("PSRAM track data overflowed (samples)");
        instruments = memory::psram_resident_init<Instrument>(mem.psram, sample_count);
        if (!instruments) return fail("PSRAM track data overflowed (instruments)");
    }

    if (!r.seek(kOrderTableOffset)) return fail("file truncated before the order table");
    auto* order_bytes = reinterpret_cast<uint8_t*>(order);
    if (order_count > 0) r.bytes(order_bytes, order_count);
    if (!r.ok()) return fail("file truncated inside the order table");
    for (uint32_t i = 0; i < sample_count; ++i) {
        samples[i].file_offset = r.u16();
    }
    for (uint32_t i = 0; i < pattern_count; ++i) {
        patterns[i].psram_offset = r.u16();
    }
    if (!r.ok()) return fail("file truncated inside the parapointer tables");

    // Стерео по правилу OpenMPT: бит 0x80 masterVolume или файл, в котором
    // OpenMPT узнаёт версию, - ModPlug по отпечатку заголовка (cwtv 0x1320,
    // special 0, число order кратно 16, ultraClicks 0, флаги только из 0x50,
    // таблица панорамы, паттерны после сэмплов; ModPlug 1.0 alpha бит стерео не
    // ставит) и OpenMPT по cwtv 0x5xxx (кроме NESMusa, Graoumf Tracker и
    // Liquid Tracker с тем же номером).
    const bool offsets_canonical = sample_count > 0 && pattern_count > 0 && patterns[0].psram_offset > samples[0].file_offset;
    const bool modplug_or_schism = cwtv == 0x1320 && special == 0 && (order_count & 0x01u) == 0 && ultra_clicks == 0 && (header_flags & ~0x50u) == 0 &&
                                   use_panning_table == kPanningTablePresent && offsets_canonical;
    const bool modplug        = modplug_or_schism && (order_count & 0x0fu) == 0;
    const bool liquid_tracker = reserved2 == 0 && ultra_clicks == 16 && channels_raw[1] != 1;
    const bool openmpt        = (cwtv & kTrackerMask) == 0x5000u && (cwtv & 0xff00u) != 0x5700u && cwtv != 0x5447u && !liquid_tracker && (cwtv & 0x0fffu) != 0;
    const bool is_stereo      = (master_volume_raw & kMasterVolumeStereo) != 0 || modplug || openmpt;
    // Чем сделан: старший нибл cwtv, у ST3 и IT - с версией.
    {
        static constexpr const char* kPrograms[] = {nullptr,          "Scream Tracker", "Imago Orpheus", "Impulse Tracker",
                                                    "Schism Tracker", "OpenMPT",        "BeRoTracker",   "CreamTracker"};
        const uint32_t id                        = cwtv >> 12;
        const char* name                         = modplug ? "ModPlug Tracker" : id < 8 ? kPrograms[id] : nullptr;
        if (name != nullptr) model::set_program(out, name, 20, !modplug && (id == 1 || id == 3) ? cwtv & 0x0fffu : 0);
    }
    // Настоящий ST3 - cwtv 0x1xxx без отпечатков других трекеров с тем же
    // номером: ModPlug и Schism (как выше, число order чётное), Velvet Studio,
    // PlayerPRO и Impulse Tracker до 1.03 (флаги 0 или 8, без таблицы
    // панорамы). Sound Club 2 не отличается.
    const bool other_as_st3_20 =
        cwtv == 0x1320 && special == 0 && ultra_clicks == 0 && use_panning_table != kPanningTablePresent && (header_flags == 0 || header_flags == 8);
    const bool genuine_st3 = st3 && !modplug_or_schism && !other_as_st3_20;

    // Таблица панорамы каналов - сразу за парапоинтерами.
    uint8_t panning_table[kHeaderChannels] = {};
    if (use_panning_table == kPanningTablePresent) {
        r.bytes(panning_table, sizeof(panning_table));
        if (!r.ok()) return fail("file truncated inside the channel panning table");
    }

    // Парапоинтер за концом файла - пустой паттерн, как у OpenMPT (файл
    // обрезан), а не отказ всему треку.
    for (uint32_t i = 0; i < pattern_count; ++i) {
        if (patterns[i].psram_offset * kParagraphBytes + 2 >= file_size) patterns[i].psram_offset = 0;
    }

    // --- Резидентные метаданные ---
    out.channel_count = channel_count;
    // Как у OpenMPT: ST3 не берёт из шапки скорость 255 и темп 32 и ниже,
    // остальные трекеры - темп ниже 33 как 32.
    out.default_speed = (speed_raw == 0 || (speed_raw == 255 && genuine_st3)) ? model::kDefaultSpeed : speed_raw;
    out.default_tempo = (tempo_raw <= model::kMinTempo) ? (genuine_st3 ? model::kDefaultTempo : model::kMinTempo) : tempo_raw;
    // GlobalVolume S3M 0..64 -> шкала 0..128.
    out.default_global_volume = static_cast<uint8_t>((global_vol_raw > kVolumeMax ? kVolumeMax : global_vol_raw) * 2);
    // Предусиление как у OpenMPT: max(masterVolume & 0x7F, 0x10); 2 и 0x12 -
    // 0x20, 0 в младших битах - 48 (так читает и ST3). У моно-файла - *8/11
    // с округлением: оба эталона делят, иначе моно на 2.8 дБ громче. Ветка
    // старого формата с masterVolume меньше 8 не воспроизводится.
    if (master_volume_raw == 2 || master_volume_raw == (2 | 0x10u)) {
        out.sample_preamp = 0x20;
    } else if ((master_volume_raw & ~kMasterVolumeStereo) == 0) {
        out.sample_preamp = 48;
    } else {
        out.sample_preamp = std::max<uint8_t>(master_volume_raw & ~kMasterVolumeStereo, 0x10);
    }
    if (!is_stereo) out.sample_preamp = static_cast<uint8_t>((out.sample_preamp * 8u + 5u) / 11u);
    // Schism Tracker: в версии дни от 2009-10-31, у 0x4FFF - в reserved2.
    constexpr uint32_t kSchismDays2018_11_12 = 3299;
    constexpr uint32_t kSchismDays2021_05_02 = 4201;
    const uint32_t schism_days               = cwtv == 0x4fffu ? reserved2 : cwtv - 0x4050u;
    const bool schism                        = (cwtv & kTrackerMask) == 0x4000u && cwtv != 0x4100u;
    // Чип AdLib - как у OpenMPT: 36, у Schism до 2018-11-12 - 64, моно - *8/11.
    out.opl_volume = schism && schism_days < kSchismDays2018_11_12 ? 64 : 36;
    if (!is_stereo) out.opl_volume = static_cast<uint8_t>((out.opl_volume * 8u + 5u) / 11u);

    set_channel_panning(channels_raw, channel_count, is_stereo, genuine_st3, panning_table, out);

    out.frequency_model = model::FrequencyModel::Amiga; // у S3M питч по периодам, как у MOD, с приведением к c5speed сэмпла
    out.quirks = model::kQuirkS3mVolSlideDownPriority | model::kQuirkFineSlideInParam | model::kQuirkS3mRetrigOnZero | model::kQuirkS3mArpeggioMemory |
                 model::kQuirkS3mOffsetWrapInLoop | model::kQuirk7BitPanning; // Xxx: 0..0x80, A4 - surround
    // amigaLimits: период в границах 113..856, как у OpenMPT. Без него ноты вне
    // C-3..B-5 не режутся.
    if (header_flags & kFlagAmigaLimits) out.quirks |= model::kQuirkAmigaLimits;
    if (cwtv == kCwtvSt300 || (header_flags & kFlagFastVolSlides) != 0) out.quirks |= model::kQuirkS3mFastVolSlides;
    if (!schism && cwtv > kCwtvSt301) out.quirks |= model::kQuirkS3mOplPortaJumps;
    // Общая память ST3: не у ModPlug, Schism, IT, Imago Orpheus и PlayerPRO.
    const uint32_t tracker = cwtv >> 12;
    if (!modplug_or_schism && (tracker < 2 || tracker > 4)) out.quirks |= model::kQuirkS3mSharedEffectMemory;
    // Высота в герцах у Impulse Tracker и Schism Tracker с 2021-05-02, как у OpenMPT.
    const bool schism_hertz = schism && cwtv >= 0x4050u && schism_days >= kSchismDays2021_05_02;
    if ((cwtv & kTrackerMask) == 0x3000u || schism_hertz) out.quirks |= model::kQuirkPeriodsInHertz;
    out.flow_mode        = model::kFlowLoopGlobalTarget | model::kFlowLoopEndAdvancesRow | model::kFlowLoopResetOnPattern;
    out.restart_position = 0; // отдельного байта restart у S3M нет, повтор через order-таблицу (0xFF/0xFE)

    out.order_count = order_count;
    if (order_count > 0) {
        // Байты - в начале того же массива: расширение до 16 бит с конца не
        // затирает ещё не прочитанные.
        for (uint32_t i = order_count; i-- > 0;) {
            const uint8_t b = order_bytes[i];
            order[i]        = (b == 0xff) ? model::kOrderEnd : (b == 0xfe) ? model::kOrderSkip : static_cast<uint16_t>(b);
        }
        out.order = order;
    }

    out.pattern_count    = pattern_count;
    out.patterns         = patterns;
    out.sample_count     = sample_count;
    out.samples          = samples;
    out.instrument_count = sample_count;
    out.instruments      = instruments;

    // --- Заголовки сэмплов ---
    // Адреса GUS в заголовках сэмплов пишут все версии ST3, кроме ранних 3.00:
    // файл с непустыми сэмплами без них сделан не в ST3, как у OpenMPT.
    bool any_samples       = false;
    uint16_t gus_addresses = 0;
    uint8_t shdr[kSampleHeaderBytes];
    model::OplPatch* opl_patches = nullptr;
    // Общее у сэмплов и инструментов AdLib.
    const auto set_instrument = [&](uint32_t i, uint32_t c5, uint8_t volume) {
        SampleDescriptor& sd      = samples[i];
        sd.c5_speed               = (c5 == 0) ? 8363 : std::max<uint32_t>(c5, 1024);
        sd.relative_note          = 0;
        sd.finetune               = 0; // у S3M нет поля finetune, питч целиком из c5speed
        sd.default_volume         = (volume > kVolumeMax) ? kVolumeMax : volume;
        sd.default_panning        = -1; // панорама в S3M - свойство канала, не сэмпла
        Instrument& ins           = instruments[i];
        ins.global_volume         = kGlobalVolumeMax;
        ins.default_sample_index  = static_cast<uint16_t>(i);
        ins.note_to_sample_ranges = nullptr; // S3M: инструмент == сэмпл, как MOD
    };
    for (uint32_t i = 0; i < sample_count; ++i) {
        SampleDescriptor& sd = samples[i];
        const uint32_t pp    = sd.file_offset; // парапоинтер из таблицы
        sd.file_offset       = 0;
        const uint32_t base  = pp * kParagraphBytes;
        if (pp == 0 || base + kSampleHeaderBytes > file_size) continue; // пустой слот, SampleDescriptor остаётся по умолчанию

        if (!r.seek(base)) continue;
        r.bytes(shdr, kSampleHeaderBytes);
        if (!r.ok()) continue;
        if (shdr[kSampleTypeOffset] <= kSampleTypePcm) {
            if (le32(shdr + kSampleLengthOffset) != 0) any_samples = true;
            gus_addresses |= le16(shdr + kSampleGusAddressOffset);
        }

        if (shdr[kSampleTypeOffset] == kSampleTypeAdlib) {
            if (opl_patches == nullptr) {
                opl_patches = memory::psram_resident_init<model::OplPatch>(mem.psram, sample_count);
                if (opl_patches == nullptr) return fail("PSRAM track data overflowed (AdLib instruments)");
                out.opl_patches = opl_patches;
            }
            std::memcpy(opl_patches[i].reg, shdr + kSampleOplOffset, sizeof(opl_patches[i].reg));
            sd.encoding = SampleEncoding::Opl;
            // ST3 берёт у AdLib младшие 16 разрядов частоты.
            const uint32_t c5 = le32(shdr + kSampleC5SpeedOffset) & (genuine_st3 ? 0xffffu : 0xffffffffu);
            set_instrument(i, c5, shdr[kSampleVolumeOffset]);
            continue;
        }
        if (shdr[kSampleTypeOffset] != kSampleTypePcm) continue; // пустой слот
        const uint32_t data_offset    = sample_data_offset(shdr);
        const uint32_t length_samples = le32(shdr + kSampleLengthOffset);
        const uint8_t volume          = shdr[kSampleVolumeOffset];
        const uint8_t pack            = shdr[kSamplePackOffset];
        const uint8_t flags           = shdr[kSampleFlagsOffset];
        const bool loop_flag          = (flags & kSampleLoop) != 0;
        const bool is_stereo          = (flags & kSampleStereo) != 0;
        const bool is_16bit           = (flags & kSample16Bit) != 0;
        const uint32_t c5speed        = le32(shdr + kSampleC5SpeedOffset);

        // 4 у 8-битного моно - ModPlug-ADPCM; у остальных 4 ничего не значит, как у
        // OpenMPT. Другие значения - мусор в заголовке.
        const bool is_adpcm            = pack == kPackAdpcm && !is_16bit && !is_stereo;
        const uint32_t bytes_per_frame = (is_16bit ? 2u : 1u) * (is_stereo ? 2u : 1u);
        const uint32_t length_bytes    = is_adpcm ? model::kAdpcmTableBytes + (length_samples + 1u) / 2u : length_samples * bytes_per_frame;
        const bool known_pack          = pack == 0 || pack == kPackAdpcm;
        if (known_pack && data_offset + length_bytes > file_size) { // заявленная длина не влезает в файл: битый сэмпл
            ++g_tracker_load_stats.samples_dropped;
            continue;
        }

        sd.encoding = is_16bit ? SampleEncoding::Pcm16 : SampleEncoding::Pcm8;
        if (is_adpcm) sd.encoding = SampleEncoding::ModPlugAdpcm4;
        if (!known_pack) sd.encoding = SampleEncoding::Unsupported;
        // Стерео берётся левым каналом, как у IT: S3M хранит каналы
        // раздельно, левый первым, и первые length_samples значений -
        // готовое моно.
        sd.channels       = 1;
        sd.length_samples = length_samples;
        sd.loop_start     = le32(shdr + kSampleLoopStartOffset);
        uint32_t loop_end = le32(shdr + kSampleLoopEndOffset);
        if (loop_end > sd.length_samples) loop_end = sd.length_samples;
        sd.loop_end           = loop_end;
        sd.loop_enabled       = loop_flag && loop_end > sd.loop_start;
        sd.loop_bidirectional = false; // у S3M нет ping-pong петли (в отличие от XM/IT)
        sd.file_offset        = data_offset;
        sd.signed_pcm         = (ffi != 2); // ffi - на весь файл
        // c5 у ST3 не выше 65535, у всех не ниже 1024 - как у OpenMPT.
        const uint32_t c5_limited = (genuine_st3 && c5speed > 0xffff) ? 0xffff : c5speed;
        // Кодек и прореживание - после паттернов (choose_resident_encoding).
        sd.source_length_samples = length_samples;
        set_instrument(i, c5_limited, volume);
    }

    const bool st3_saved = genuine_st3 && !(any_samples && gus_addresses == 0 && cwtv != kCwtvSt300);
    if (st3_saved) out.quirks |= model::kQuirkS3mIgnoreCombinedFineSlides;
    // Подмена сэмпла номером без ноты: ST3 с драйвером SoundBlaster (адресов
    // GUS не больше одного) и Impulse Tracker, как у OpenMPT.
    if ((st3_saved && gus_addresses <= 1) || (cwtv & kTrackerMask) == 0x3000u) out.quirks |= model::kQuirkLoneInstrumentSwap;

    // --- Паттерны ---
    PatternCell cells[kMaxChannels];
    for (uint32_t p = 0; p < pattern_count; ++p) {
        const uint32_t pp        = patterns[p].psram_offset; // парапоинтер из таблицы
        patterns[p].psram_offset = Pattern::kInvalidOffset;

        // +2: поле длины упакованных данных пропускается, ему не доверяют (как OpenMPT).
        if (pp != 0 && !r.seek(pp * kParagraphBytes + 2)) return fail("file truncated inside pattern data");
        ParamMemory memo;
        memo.shared    = (out.quirks & model::kQuirkS3mSharedEffectMemory) != 0;
        bool truncated = false; // данные паттерна кончились с файлом: дальше пустые строки, как у OpenMPT
        const char* e  = pack_pattern(mem, kRowsPerPattern, channel_count, cells, patterns[p], [&](uint32_t) -> const char* {
            if (pp == 0 || truncated) {
                // Пустой паттерн - законная дырка в списке паттернов.
                for (uint32_t ch = 0; ch < channel_count; ++ch) {
                    cells[ch] = PatternCell{};
                }
                return nullptr;
            }
            if (!read_packed_row(r, channel_count, dropped_channels, memo, cells)) {
                truncated = true;
                r.clear_error();
            }
            return nullptr;
        });
        if (e) return fail(e);
        patterns[p].channel_count = channel_count;
    }

    // Паттерны упакованы, объём известен точно, остаток PSRAM отдаётся
    // сэмплам. Строго после упаковки паттернов и до первого сэмпла: если
    // раньше, паттерны дорастают поверх зоны сэмплов.
    memory::psram_freeze_track_data(mem.psram);
    // Кодек по точной сумме страниц всех сэмплов.
    soundsinth::codec::choose_resident_encoding(out, memory::psram_free_page_count(mem.psram));

    // --- Сэмплы: перепаковка в Raw8/Dpcm8/Raw16, прореживание больших
    // высокочастотных 16-битных сэмплов. ---
    count_nonresident_samples(out);
    note_source_end(out);
    // metadata_only: PCM вытянет load_sample_pcm() позже, по одному.
    if (metadata_only) return true;
    load_all_sample_pcm(src, mem, out);
    return true;
}

} // namespace soundsinth::tracker::s3m
