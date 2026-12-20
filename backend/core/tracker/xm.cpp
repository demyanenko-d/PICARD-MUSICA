// SPDX-License-Identifier: MIT
#include "core/tracker/xm.h"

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

namespace soundsinth::tracker::xm {

namespace {

using model::Effect;
using model::Envelope;
using model::EnvelopePoint;
using model::Instrument;
using model::KeymapRange;
using model::Pattern;
using model::PatternCell;
using model::SampleDescriptor;
using model::SampleEncoding;
using model::SlideRate;
using model::Song;
using model::VolumeColumnType;

constexpr uint32_t kFileHeaderOffset     = 60; // за sig[17]+songName[20]+eof(1)+trackerName[20]+version(2)
constexpr uint32_t kFileHeaderFixedBytes = 20; // headerSize(4) + orders..tempo (8 полей по 2 байта)
// Спецификация FT2 - 32 канала, но расширенный XM (OpenMPT и другие)
// пишет до 64 в том же 16-битном поле, встречаются файлы с 34-64
// каналами. PatternPacker рассчитан на маску до 64 каналов.
constexpr uint8_t kMaxChannels = 64;
static_assert(kMaxChannels <= model::kMaxPatternChannels, "the packer row mask is 64 channels");
constexpr uint32_t kInstrumentHeaderMinBytes = 29; // size(4)+name(22)+type(1)+numSamples(2)
// За 29 байтами - sampleHeaderSize (4 байта), за ним XMInstrument: без
// пропуска флаги огибающих и keymap сдвинуты.
constexpr uint32_t kSampleHeaderSizeFieldBytes = 4;
constexpr uint32_t kInstrumentStructBytes      = 230;   // XMInstrument: sampleMap, огибающие и прочее
constexpr uint32_t kSampleHeaderBytes          = 40;    // XMSample
constexpr uint32_t kSampleMapKeys              = 96;    // клавиш в sampleMap
constexpr uint8_t kEnvelopePoints              = 12;    // точек огибающей, в таблице по два слова на точку
constexpr uint8_t kEnvEnabled                  = 0x01u; // биты флагов огибающей
constexpr uint8_t kEnvSustain                  = 0x02u;
constexpr uint8_t kEnvLoop                     = 0x04u;

// Эффекты XM: 0-9, затем A-Z = 10-35, как у OpenMPT; 0-C и E-семья - общий
// разбор ProTracker, как у MOD.
constexpr uint8_t fx(char c) {
    return static_cast<uint8_t>(c <= '9' ? c - '0' : c - 'A' + 10);
}

void decode_effect(uint8_t command, uint8_t param, model::EffectCommand& out) {
    switch (command) {
        case fx('D'): {
            const uint8_t row = static_cast<uint8_t>((param >> 4) * 10 + (param & 0x0fu)); // BCD, как у MOD/S3M
            out.type          = Effect::PatternBreak;
            out.param         = row; // до 165, у XM 63 не предел
            break;
        }
        case fx('F'):
            out.type  = (param < 0x20) ? Effect::SetSpeed : Effect::SetTempo;
            out.param = param;
            break;
        // Gxx/Hxy в XM - шкала 0..64, PlayState::global_volume - 0..128 (как
        // IT): Gxx умножается на 2 здесь, при загрузке, как и в S3M; Hxy - как
        // есть, шаг вдвое берёт диспетчер (ниблы x2 в байт не влезают).
        case fx('G'):
            out.type  = Effect::SetGlobalVolume;
            out.param = static_cast<uint8_t>(param > 64 ? 128 : param * 2);
            break;
        case fx('H'):
            out.type  = Effect::GlobalVolumeSlide;
            out.param = param;
            break;
        case fx('K'):
            out.type  = Effect::KeyOff;
            out.param = param;
            break;
        case fx('L'):
            out.type  = Effect::SetEnvelopePosition;
            out.param = param;
            break;
        case fx('P'):
            out.type  = Effect::PanningSlide;
            out.param = param;
            break;
        case fx('R'):
            out.type  = Effect::RetriggerXm;
            out.param = param;
            break;
        case fx('T'):
            out.type  = Effect::Tremor;
            out.param = param;
            break;
        case fx('X'): { // сверхтонкое портаменто, X1x/X2x
            const uint8_t sub       = param >> 4;
            const uint8_t sub_param = param & 0x0fu;
            if (sub == 1) {
                out.type  = Effect::PortaUp;
                out.rate  = SlideRate::ExtraFine;
                out.param = sub_param;
            } else if (sub == 2) {
                out.type  = Effect::PortaDown;
                out.rate  = SlideRate::ExtraFine;
                out.param = sub_param;
            } else {
                ++g_tracker_load_stats.effect_cells_dropped;
            }
            break;
        }
        case fx('Y'):
            out.type  = Effect::Panbrello;
            out.param = param;
            break;
        case fx('Z'):
            out.type  = Effect::SetMidiMacro;
            out.param = param;
            break;
        default:
            if (command <= fx('E')) {
                decode_protracker_effect(command, param, out); // 0..C, E - общие с MOD
            } else {
                ++g_tracker_load_stats.effect_cells_dropped; // I, J, M, N, O, Q, S, U, V, W - в FT2 не задействованы
            }
            break;
    }
}

// Колонка громкости XM, как у OpenMPT.
void decode_volume(uint8_t vol, model::VolumeColumnCommand& out) {
    if (vol >= 0x10 && vol <= 0x50) {
        out.type  = VolumeColumnType::SetVolume;
        out.param = static_cast<uint8_t>(vol - 0x10);
        return;
    }
    if (vol < 0x60) return; // None
    const uint8_t idx = (vol - 0x60) >> 4;
    const uint8_t p   = vol & 0x0fu;
    switch (idx) {
        case 0:
            out.type  = VolumeColumnType::SlideDown;
            out.param = p;
            break;
        case 1:
            out.type  = VolumeColumnType::SlideUp;
            out.param = p;
            break;
        case 2:
            out.type  = VolumeColumnType::FineSlideDown;
            out.param = p;
            break;
        case 3:
            out.type  = VolumeColumnType::FineSlideUp;
            out.param = p;
            break;
        case 4:
            out.type  = VolumeColumnType::VibratoSpeed;
            out.param = p;
            break;
        case 5:
            out.type  = VolumeColumnType::VibratoDepth;
            out.param = p;
            break;
        case 6:
            out.type  = VolumeColumnType::SetPanning;
            out.param = static_cast<uint8_t>(p * 4);
            break; // 0x0..0xF -> 0..60, до 64 не доходит, как у FT2
        case 7:
            out.type  = VolumeColumnType::PanSlideLeft;
            out.param = p;
            break;
        case 8:
            out.type  = VolumeColumnType::PanSlideRight;
            out.param = p;
            break;
        case 9:
            out.type  = VolumeColumnType::TonePorta;
            out.param = p;
            break;
        default:
            break;
    }
}

uint8_t decode_note(uint8_t raw) {
    if (raw == 97) return model::kNoteOff;
    if (raw >= 1 && raw <= 96) return static_cast<uint8_t>(raw - 1);
    return model::kNoteNone;
}

struct RawSampleHdr {
    uint32_t length_bytes, loop_start_bytes, loop_len_bytes;
    uint32_t file_offset; // начало PCM: подряд за заголовками сэмплов инструмента
    uint8_t vol;
    int8_t finetune;
    uint8_t flags;
    uint8_t pan;
    int8_t relnote;
    uint8_t reserved;
    // Автовибрато инструмента, одно на все его сэмплы (vibType XM совпадает
    // с SampleDescriptor::VibType 0..3).
    uint8_t vib_type = 0, vib_sweep = 0, vib_depth = 0, vib_rate = 0;
};

// Сжатие ModPlug-ADPCM: признак - байт reserved заголовка сэмпла 0xAD, и
// только у 8-битного моно. Данных у такого сэмпла в файле не length, а 16
// байт таблицы плюс по полбайта на отсчёт; шаг на length сбивает разбор всех
// следующих инструментов.
constexpr uint8_t kSampleAdpcm = 0xadu;

// Биты flags заголовка сэмпла.
constexpr uint8_t kSampleLoop     = 0x01u;
constexpr uint8_t kSampleBidiLoop = 0x02u;
constexpr uint8_t kSample16Bit    = 0x10u;
constexpr uint8_t kSampleStereo   = 0x20u;

bool sample_is_adpcm(uint8_t flags, uint8_t reserved) {
    return reserved == kSampleAdpcm && (flags & (kSample16Bit | kSampleStereo)) == 0;
}

uint32_t sample_data_bytes(uint32_t length_bytes, bool adpcm) {
    return adpcm ? 16u + (length_bytes + 1u) / 2u : length_bytes;
}

using util::le16;
using util::le32;

// Заголовок сэмпла XMSample: поля по смещениям 0, 4, 8, 12..17, имя - 18..39.
RawSampleHdr parse_sample_header(const uint8_t (&h)[kSampleHeaderBytes]) {
    RawSampleHdr rs{};
    rs.length_bytes     = le32(h + 0);
    rs.loop_start_bytes = le32(h + 4);
    rs.loop_len_bytes   = le32(h + 8);
    rs.vol              = h[12];
    rs.finetune         = static_cast<int8_t>(h[13]);
    rs.flags            = h[14];
    rs.pan              = h[15];
    rs.relnote          = static_cast<int8_t>(h[16]);
    rs.reserved         = h[17];
    return rs;
}

// Дескриптор из заголовка сэмпла. ft2_finetune_precision - младшие три бита
// finetune отброшены, как у FT2.
void fill_sample_descriptor(const RawSampleHdr& rs, bool ft2_finetune_precision, SampleDescriptor& sd) {
    const bool is_16bit = (rs.flags & kSample16Bit) != 0;
    // Стерео (0x20): в файле левый канал, за ним правый, у каждого дельты с
    // нуля. Звучит левый, как у IT и S3M: длина и границы петли пополам.
    const uint32_t channel_div    = (rs.flags & kSampleStereo) != 0 ? 2u : 1u;
    const uint32_t length_samples = (is_16bit ? rs.length_bytes / 2 : rs.length_bytes) / channel_div;
    const uint32_t loop_start     = is_16bit ? rs.loop_start_bytes / 2 : rs.loop_start_bytes;
    const uint32_t loop_len       = is_16bit ? rs.loop_len_bytes / 2 : rs.loop_len_bytes;

    sd.encoding       = is_16bit ? SampleEncoding::XmDelta16 : SampleEncoding::XmDelta8;
    sd.channels       = 1;
    sd.length_samples = length_samples;
    sd.loop_start     = loop_start / channel_div;
    uint32_t loop_end = (loop_start + loop_len) / channel_div;
    if (loop_end > length_samples) loop_end = length_samples;
    sd.loop_end = loop_end;
    // Автовибрато - шкалы XM как есть (vibType 0..3 совпадает с VibType).
    sd.vib_rate  = rs.vib_rate;
    sd.vib_depth = rs.vib_depth;
    sd.vib_sweep = rs.vib_sweep;
    sd.vib_type  = static_cast<SampleDescriptor::VibType>(rs.vib_type & 0x03u);
    // Петлю включает любой из битов 0x01 и 0x02: 0x02 (ping-pong) бывает без
    // 0x01.
    sd.loop_enabled       = (rs.flags & (kSampleLoop | kSampleBidiLoop)) != 0 && loop_end > sd.loop_start;
    sd.loop_bidirectional = (rs.flags & kSampleBidiLoop) != 0;
    sd.file_offset        = rs.file_offset;
    sd.c5_speed           = 8363; // поля c5speed у XM нет, питч через relative_note и finetune
    sd.relative_note      = rs.relnote;
    sd.finetune           = ft2_finetune_precision ? static_cast<int8_t>(rs.finetune & ~7) : rs.finetune;
    sd.default_volume     = (rs.vol > 64) ? 64 : rs.vol;
    sd.default_panning    = static_cast<int8_t>(rs.pan / 4); // 0..255 -> 0..63
    sd.unsupported_codec  = sample_is_adpcm(rs.flags, rs.reserved);
    // Кодек и прореживание - после всех заголовков (choose_resident_encoding).
    sd.source_length_samples = length_samples;
}

// Ячейка паттерна: первый байт со старшим битом - маска полей, иначе это
// нота и за ней все четыре поля, как у OpenMPT.
constexpr uint8_t kCellPacked     = 0x80u;
constexpr uint8_t kCellNote       = 0x01u;
constexpr uint8_t kCellInstrument = 0x02u;
constexpr uint8_t kCellVolume     = 0x04u;
constexpr uint8_t kCellCommand    = 0x08u;
constexpr uint8_t kCellParam      = 0x10u;

PatternCell read_cell(BinaryReader& r) {
    PatternCell cell;
    const uint8_t b0     = r.u8();
    const uint8_t fields = (b0 & kCellPacked) ? b0 : 0xffu;
    if (fields & kCellNote) cell.note = decode_note((b0 & kCellPacked) ? r.u8() : b0);
    if (fields & kCellInstrument) {
        const uint8_t ins = r.u8();
        cell.instrument   = (ins == 0xff) ? 0 : ins;
    }
    if (fields & kCellVolume) decode_volume(r.u8(), cell.volume);
    const uint8_t command = (fields & kCellCommand) ? r.u8() : 0;
    const uint8_t param   = (fields & kCellParam) ? r.u8() : 0;
    if (command | param) decode_effect(command, param, cell.effect);
    return cell;
}

constexpr bool name_has(const char* name, uint32_t len, const char* word, uint32_t word_len) {
    for (uint32_t i = 0; i + word_len <= len; ++i) {
        uint32_t k = 0;
        while (k < word_len && name[i + k] == word[k]) {
            ++k;
        }
        if (k == word_len) return true;
    }
    return false;
}

// Версия OpenMPT из имени трекера: "1.32.09.00" -> 0x01320900, по полю на
// байт, каждое поле читается как шестнадцатеричное; поле кончается точкой,
// любой другой символ кончает разбор.
constexpr uint32_t openmpt_version(const char* s, uint32_t len) {
    uint32_t version = 0;
    uint32_t value   = 0;
    uint32_t field   = 0;
    for (uint32_t i = 0; i <= len && field < 4; ++i) {
        const char c = (i < len) ? s[i] : '.';
        if (c >= '0' && c <= '9') {
            value = value * 16u + static_cast<uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            value = value * 16u + static_cast<uint32_t>(c - 'a' + 10);
        } else {
            version = (version << 8) | (value & 0xffu);
            value   = 0;
            ++field;
            if (c != '.') break;
        }
    }
    for (; field < 4; ++field) {
        version <<= 8;
    }
    return version;
}
constexpr uint32_t kOpenMptFt2Rules = 0x01220719u; // 1.22.07.19
// Ход петли как у FT2: у всех XM, кроме OpenMPT старше этих версий и ModPlug.
constexpr uint32_t kOpenMptE60Restart     = 0x01180201u; // kFT2LoopE60Restart, 1.18.02.01
constexpr uint32_t kOpenMptFt2Jumps       = 0x01200069u; // kFT2PatternLoopWithJumps, 1.20.00.69
constexpr uint32_t kOpenMptFt2PatternLoop = 0x01170302u; // kITFT2PatternLoop, 1.17.03.02
static_assert(openmpt_version("1.22.07.19", 10) == kOpenMptFt2Rules, "parsing the OpenMPT version");

constexpr uint32_t kTrackerNameBytes = 20;

// Правила FT2 по имени трекера: закон панорамирования по корню (Song::PanLaw)
// - у FastTracker II и тех, кто за ним повторяет, ветки как у OpenMPT:
//   FastTracker II                   - всегда;
//   MilkyTracker с версией в строке  - с 0.90.87;
//   OpenMPT                          - с 1.22.07.19.
// Остальные (старые конвертеры, MilkyTracker без версии) - линейно.
// Младшие три бита finetune FT2 отбрасывает, OpenMPT повторяет это с
// 1.22.07.19.
struct TrackerRules {
    bool ft2                    = false; // квирки FT2
    bool ft2_pan                = false;
    bool ft2_finetune_precision = true;
};

TrackerRules tracker_rules(const char (&name)[kTrackerNameBytes]) {
    TrackerRules t;
    t.ft2     = name_has(name, kTrackerNameBytes, "FastTracker", 11);
    t.ft2_pan = t.ft2;
    if (!t.ft2_pan && std::memcmp(name, "MilkyTracker", 12) == 0) {
        for (uint32_t i = 12; i < kTrackerNameBytes; ++i) {
            if (name[i] != ' ' && name[i] != 0) {
                t.ft2_pan = true;
                break;
            }
        }
    }
    if (!t.ft2_pan && std::memcmp(name, "OpenMPT ", 8) == 0) {
        t.ft2_pan                = openmpt_version(name + 8, kTrackerNameBytes - 8) >= kOpenMptFt2Rules;
        t.ft2_finetune_precision = t.ft2_pan;
    }
    return t;
}

// Огибающая XM - не больше 12 точек: в заголовке две таблицы по 24
// слова. Число точек больше 12 бывает только в битых файлах, и
// читать дальше - за концом таблиц. Правила как у OpenMPT: точки
// режутся до 12, sustain - только на существующем номере, петля -
// только если её конец не за таблицей и не раньше начала, пустая
// огибающая не включается.
SOUNDSINTH_NOINLINE Envelope* make_xm_envelope(memory::TrackMemory& mem, uint8_t env_flags, uint8_t points, uint8_t sustain, uint8_t loop_start,
                                               uint8_t loop_end, const uint8_t* raw) {
    auto* env = memory::arena_new<Envelope>(mem.resident);
    if (!env) return nullptr;
    Envelope& e       = *env;
    e.point_count     = (points > kEnvelopePoints) ? kEnvelopePoints : points;
    e.enabled         = e.point_count > 0;
    e.sustain_enabled = (env_flags & kEnvSustain) != 0 && sustain < kEnvelopePoints;
    e.loop_enabled    = (env_flags & kEnvLoop) != 0 && loop_end < kEnvelopePoints && loop_end >= loop_start;
    e.sustain_point   = sustain;
    e.sustain_end     = sustain; // XM: одна sustain-точка, не диапазон
    e.loop_start      = loop_start;
    e.loop_end        = loop_end;
    for (uint32_t pt = 0; pt < e.point_count; ++pt) {
        e.points[pt] = EnvelopePoint{le16(raw + pt * 4), static_cast<int16_t>(le16(raw + pt * 4 + 2))};
    }
    model::sanitize_tracker_envelope(e);
    return env;
}

// Автовибрато инструмента XM: одно на все его сэмплы.
struct XmAutoVibrato {
    uint8_t type = 0, sweep = 0, depth = 0, rate = 0;
};

// Расширенный заголовок инструмента XM с позиции pos: карта нот в
// sample_map, огибающие и затухание в ins, автовибрато в vib. nullptr или
// причина отказа.
SOUNDSINTH_NOINLINE const char* read_instrument_extension(BinaryReader& r, memory::TrackMemory& mem, uint32_t pos, Instrument& ins,
                                                          uint8_t (&sample_map)[kSampleMapKeys], XmAutoVibrato& vib) {
    // За sampleMap: две таблицы огибающих по 24 слова, затем байты ниже.
    constexpr uint32_t kEnvTableBytes = kEnvelopePoints * 4;
    enum : uint32_t {
        kVolPoints = 2 * kEnvTableBytes,
        kPanPoints,
        kVolSustain,
        kVolLoopStart,
        kVolLoopEnd,
        kPanSustain,
        kPanLoopStart,
        kPanLoopEnd,
        kVolFlags,
        kPanFlags,
        kVibType,
        kVibSweep,
        kVibDepth,
        kVibRate,
        kVolFade, // слово
        kTailBytes = kVolFade + 2,
    };
    uint8_t h[kTailBytes];
    r.seek(pos);
    r.bytes(sample_map, kSampleMapKeys);
    r.bytes(h, kTailBytes);
    if (!r.ok()) return "file truncated inside the extended instrument header";
    vib.type  = h[kVibType];
    vib.sweep = h[kVibSweep];
    vib.depth = h[kVibDepth];
    vib.rate  = h[kVibRate];
    if (vib.depth != 0 && vib.rate != 0) ++g_tracker_load_stats.autovibrato;
    ins.fadeout_rate  = static_cast<uint32_t>(le16(h + kVolFade)) << 1; // как у libxmp
    ins.global_volume = 128;

    // Включённая огибающая без точек - как выключенная (у OpenMPT и libxmp):
    // иначе панорама уходит к краю, а Key-Off вместо обрыва становится
    // отпусканием.
    if ((h[kVolFlags] & kEnvEnabled) && h[kVolPoints] > 0) {
        ins.volume_envelope = make_xm_envelope(mem, h[kVolFlags], h[kVolPoints], h[kVolSustain], h[kVolLoopStart], h[kVolLoopEnd], h);
        if (!ins.volume_envelope) return "resident memory overflowed (volume envelope)";
    }
    if ((h[kPanFlags] & kEnvEnabled) && h[kPanPoints] > 0) {
        ins.panning_envelope = make_xm_envelope(mem, h[kPanFlags], h[kPanPoints], h[kPanSustain], h[kPanLoopStart], h[kPanLoopEnd], h + kEnvTableBytes);
        if (!ins.panning_envelope) return "resident memory overflowed (panning envelope)";
    }
    return nullptr;
}

// Keymap инструмента XM: локальный номер сэмпла (0..num_samples-1) из
// sample_map -> глобальный, base - номер первого сэмпла инструмента.
// Диапазоны (KeymapRange, ради места в арене, как у IT) заводятся, только
// если в карте не меньше двух разных сэмплов; режутся только по смене
// сэмпла, note_offset всегда 0 (питч через SampleDescriptor::relative_note).
// false - арена переполнена.
SOUNDSINTH_NOINLINE bool build_xm_keymap(memory::TrackMemory& mem, const uint8_t (&sample_map)[kSampleMapKeys], uint16_t num_samples, uint32_t base,
                                         Instrument& ins) {
    uint16_t first_distinct = static_cast<uint16_t>(base);
    bool have_first         = false;
    bool has_multiple       = false;
    for (uint8_t local_idx : sample_map) {
        if (local_idx >= num_samples) continue;
        const uint16_t global_idx = static_cast<uint16_t>(base + local_idx);
        if (!have_first) {
            first_distinct = global_idx;
            have_first     = true;
        } else if (global_idx != first_distinct) {
            has_multiple = true;
            break;
        }
    }
    if (!has_multiple) {
        ins.note_to_sample_ranges = nullptr;
        ins.default_sample_index  = first_distinct;
        return true;
    }

    auto sample_for_note = [&](uint32_t n) -> uint16_t {
        const uint8_t local_idx = (n < kSampleMapKeys) ? sample_map[n] : 0;
        return static_cast<uint16_t>(base + (local_idx < num_samples ? local_idx : 0));
    };
    uint32_t range_count = 1;
    for (uint32_t n = 1; n < model::kNoteMapSize; ++n) {
        if (sample_for_note(n) != sample_for_note(n - 1)) ++range_count;
    }
    auto* ranges = memory::arena_new<KeymapRange>(mem.resident, range_count);
    if (!ranges) return false;
    uint32_t out_idx = 0;
    for (uint32_t n = 0; n < model::kNoteMapSize; ++n) {
        const uint16_t idx = sample_for_note(n);
        if (out_idx != 0 && idx == ranges[out_idx - 1].sample_index) continue;
        ranges[out_idx].start_note   = static_cast<uint8_t>(n);
        ranges[out_idx].sample_index = idx;
        ranges[out_idx].note_offset  = 0;
        ++out_idx;
    }
    ins.note_to_sample_ranges      = ranges;
    ins.note_to_sample_range_count = static_cast<uint8_t>(range_count);
    // При заданном keymap движок индекс не использует, но он валидный.
    ins.default_sample_index = static_cast<uint16_t>(base);
    return true;
}

// Сохранён ли XM с именем FastTracker в ModPlug Tracker до 1.16 или в
// OpenMPT 1.17 - приметы как у OpenMPT (Load_xm.cpp, madeWith). OpenMPT
// снимает с таких файлов все правила FT2. pos - первый инструмент.
enum : uint8_t { kMwFt2 = 1, kMwNewMpt = 2, kMwBidi = 4, kMwOldMpt = 8, kMwConfirmed = 16, kMwPlayerPro = 32 };

SOUNDSINTH_NOINLINE bool saved_by_modplug(BinaryReader& r, const uint8_t* hdr, uint32_t header_size, uint32_t pos, uint16_t instrument_count) {
    const char* song = reinterpret_cast<const char*>(hdr + 17);
    const char* name = reinterpret_cast<const char*>(hdr + 38);
    // Первый нуль в имени песни; memchr не годится - libc кладёт его в SRAM.
    uint32_t first = 0;
    while (first < 20 && song[first] != 0) {
        ++first;
    }
    const bool song_has_0 = first < 20;
    uint8_t mw            = kMwOldMpt;
    if (std::memcmp(name, "FastTracker v2.00   ", 20) == 0 && header_size == 276) {
        // FT2 дополняет имя песни пробелами, другие трекеры - нулями.
        const bool restart = le16(hdr + 66) != 0;
        bool spaces_after  = true;
        for (uint32_t i = first + 1; i < 20; ++i) {
            spaces_after &= song[i] == ' ';
        }
        if (song_has_0 && !restart && first != 19 && spaces_after) return false; // PlayerPRO
        mw = kMwFt2 | kMwNewMpt | ((!restart && (!song_has_0 || first == 19)) ? kMwPlayerPro : 0);
        if ((le16(hdr + 74) & 0x1000u) != 0) mw = kMwFt2 | kMwNewMpt | kMwConfirmed; // расширенный диапазон фильтра
    } else if (std::memcmp(name, "FastTracker v 2.00  ", 20) != 0) {
        return false;
    }

    bool with_samples     = false;
    int32_t last_shs      = -1;
    int32_t last_reserved = -1;
    uint8_t reserved_any  = 0;
    for (uint32_t i = 0; i < instrument_count; ++i) {
        uint8_t h[kInstrumentHeaderMinBytes + kSampleHeaderSizeFieldBytes + kInstrumentStructBytes] = {};
        if (!r.seek(pos) || pos + 4 > r.size()) return false;
        const uint32_t size = r.u32();
        r.seek(pos);
        r.bytes(h, std::min<uint32_t>({size, sizeof(h), r.size() - pos}));
        const uint16_t num  = le16(h + 27);
        const uint32_t shs  = le32(h + 29);
        const uint8_t* inst = h + kInstrumentHeaderMinBytes + kSampleHeaderSizeFieldBytes;
        if (mw == kMwOldMpt) return size == 245 || size == 263; // ModPlug 1.0 alpha, beta
        if (num == 0) {
            if (size == 263 && shs == 0 && (mw & kMwNewMpt)) {
                mw |= kMwConfirmed;
            } else if ((mw & kMwFt2) && size != 33) {
                mw = 0; // не FT2 и не ModPlug
            }
            if (size != 33) {
                mw &= ~kMwPlayerPro;
            } else if (shs > kSampleHeaderBytes && (mw & kMwPlayerPro)) {
                if (with_samples || (last_shs != -1 && static_cast<int32_t>(shs) != last_shs)) mw = kMwPlayerPro | kMwConfirmed;
                last_shs = static_cast<int32_t>(shs);
            }
            pos += size;
            continue;
        }
        with_samples = true;
        if ((inst[208] | inst[209] | inst[210] | inst[211] | inst[214]) != 0) mw &= ~(kMwOldMpt | kMwNewMpt | kMwPlayerPro); // MIDI
        if (size != 263 || h[26] != 0) mw &= ~kMwPlayerPro;
        if (!(mw & kMwConfirmed) && (mw & kMwPlayerPro) &&
            ((!(inst[200] & 4) && inst[195] == 0xff && inst[196] == 0xff) || (!(inst[201] & 4) && inst[198] == 0xff && inst[199] == 0xff))) {
            mw = static_cast<uint8_t>((mw | kMwConfirmed) & ~kMwNewMpt);
        }
        uint32_t sp   = pos + size;
        uint32_t data = 0;
        for (uint32_t s = 0; s < num; ++s, sp += kSampleHeaderBytes) {
            uint8_t sh[kSampleHeaderBytes];
            r.seek(sp);
            r.bytes(sh, sizeof(sh));
            if (!r.ok()) return false;
            const uint8_t res  = sh[17];
            reserved_any      |= res;
            if (res != 0 && res != kSampleAdpcm) mw &= ~(kMwOldMpt | kMwNewMpt);
            if (last_reserved != -1 && last_reserved != res) mw &= ~kMwPlayerPro;
            last_reserved = res;
            if (sh[15] != 128 || ((sh[13] & 0x0f) && sh[13] != 127)) mw &= ~kMwPlayerPro;
            if ((mw & kMwFt2) && (mw & (kMwNewMpt | kMwPlayerPro)) && !(mw & kMwConfirmed)) {
                // FT2 пишет в reserved длину имени сэмпла: за ней только пробелы.
                bool named = res > 22;
                for (uint32_t k = res; !named && k < 22; ++k) {
                    named = sh[18 + k] != ' ';
                }
                if (named) mw |= kMwConfirmed;
            }
            if ((sh[14] & 3) == 3 && (mw & kMwNewMpt)) mw |= kMwBidi; // ModPlug до 1.11
            data += sample_data_bytes(le32(sh), sample_is_adpcm(sh[14], res));
        }
        pos = sp + data;
    }
    if (reserved_any == 0 && (mw & kMwNewMpt) && song_has_0) mw |= kMwConfirmed;
    // Хвост файла - лишний медленный запрос к носителю: только когда без него
    // ответа нет.
    if (!(mw & (kMwNewMpt | kMwBidi))) return false;
    if (mw & kMwConfirmed) return true;

    // Блоки за сэмплами: комментарий, MIDI, имена паттернов и каналов,
    // плагины. XTPM - расширения OpenMPT 1.17, тоже без правил FT2.
    const uint32_t end = r.size();
    for (const char* id : {"text", "MIDI", "PNAM", "CNAM"}) {
        uint8_t c[8];
        if (pos + 8 > end || !r.seek(pos)) break;
        r.bytes(c, sizeof(c));
        if (std::memcmp(c, id, 4) != 0) continue;
        mw  = static_cast<uint8_t>((mw | kMwConfirmed) & ~kMwPlayerPro);
        pos = pos + 8 + le32(c + 4);
    }
    while (pos + 9 <= end && r.seek(pos)) {
        uint8_t c[8];
        r.bytes(c, sizeof(c));
        if (std::memcmp(c, "XTPM", 4) == 0) return true;
        if (std::memcmp(c, "MODU", 4) == 0) return false; // BeRoTracker
        const uint32_t chunk = le32(c + 4);
        if (std::memcmp(c, "IMPI", 4) == 0 || std::memcmp(c, "IMPS", 4) == 0 || std::memcmp(c, "STPM", 4) == 0 || chunk > end - pos - 8) break;
        mw  = static_cast<uint8_t>((mw | kMwConfirmed) & ~kMwPlayerPro);
        pos = pos + 8 + chunk;
    }
    return (mw & kMwConfirmed) && (mw & (kMwNewMpt | kMwBidi));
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

    // Заголовок файла (XMFileHeader) - сигнатура, затем остаток до таблицы
    // order, без прыжков.
    uint8_t hdr[kFileHeaderOffset + kFileHeaderFixedBytes];
    constexpr uint32_t kSignatureBytes = 17;
    r.bytes(hdr, kSignatureBytes);
    if (!r.ok() || std::memcmp(hdr, "Extended Module: ", kSignatureBytes) != 0) return fail("no XM signature");
    r.bytes(hdr + kSignatureBytes, sizeof(hdr) - kSignatureBytes);
    if (!r.ok()) return fail("file truncated inside the header");
    std::memcpy(out.title, hdr + 17, 20);
    char tracker_name[kTrackerNameBytes];
    std::memcpy(tracker_name, hdr + 38, kTrackerNameBytes);
    model::set_program(out, tracker_name, kTrackerNameBytes);

    const uint16_t xm_version = le16(hdr + 58);
    if (xm_version < 0x0104) return fail("old XM 1.02/1.03 (8-byte pattern header) are not supported");
    out.format_version               = xm_version;
    const uint32_t header_size       = le32(hdr + 60);
    const uint16_t order_count       = le16(hdr + 64);
    const uint16_t restart_raw       = le16(hdr + 66); // restartPos: с какой позиции order играть после конца
    const uint16_t channel_count_raw = le16(hdr + 68);
    const uint16_t pattern_count     = le16(hdr + 70);
    const uint16_t instrument_count  = le16(hdr + 72);
    const uint16_t header_flags      = le16(hdr + 74);
    const uint16_t speed_raw         = le16(hdr + 76);
    const uint16_t tempo_raw         = le16(hdr + 78);
    if (channel_count_raw == 0 || channel_count_raw > kMaxChannels) return fail("channel count outside the supported range");
    if (order_count > 256 || pattern_count > 256 || instrument_count > 255) return fail("header outside sane limits (not XM?)");
    const uint8_t channel_count = static_cast<uint8_t>(channel_count_raw);

    const uint32_t order_table_bytes   = (header_size > kFileHeaderFixedBytes) ? (header_size - kFileHeaderFixedBytes) : 0;
    uint8_t order_bytes[256]           = {};
    const uint32_t order_bytes_to_read = std::min<uint32_t>(order_table_bytes, sizeof(order_bytes));
    r.bytes(order_bytes, order_bytes_to_read);
    if (!r.ok()) return fail("file truncated inside the order table");

    // --- Резидентные метаданные ---
    out.channel_count         = channel_count;
    out.default_speed         = (speed_raw == 0) ? model::kDefaultSpeed : speed_raw;
    out.default_tempo         = (tempo_raw < model::kMinTempo) ? model::kDefaultTempo : tempo_raw;
    out.default_global_volume = 128; // у XM нет поля глобальной громкости в заголовке
    // Поля preamp у XM нет: 48, умолчание OpenMPT.
    out.sample_preamp   = 48;
    out.frequency_model = (header_flags & 0x01u) ? model::FrequencyModel::Linear : model::FrequencyModel::Amiga;
    out.quirks          = model::kQuirkXmVolColumnBeforeEffect; // свойство формата XM, от трекера не зависит
    // FT2 обрывает канал в обоих случаях: сэмпл пустой и инструмент не даёт
    // сэмпла на эту ноту.
    out.quirks |= model::kQuirkCutOnEmptySample | model::kQuirkCutOnUnmappedNote | model::kQuirkGlissandoNearest;
    // Позиция повтора за концом order - 0, как у libxmp: иначе следующая
    // позиция не находится, песня обрывается.
    out.restart_position = restart_raw < order_count ? restart_raw : 0;

    out.order_count = order_count;
    if (order_count > 0) {
        auto* order = memory::arena_new<uint16_t>(mem.resident, order_count);
        if (!order) return fail("resident memory overflowed (order)");
        for (uint32_t i = 0; i < order_count; ++i) {
            const uint8_t b = (i < order_bytes_to_read) ? order_bytes[i] : 0;
            // Своих маркеров skip/end у XM нет: номер вне диапазона - пропуск позиции, позиция не теряется.
            order[i] = (b < pattern_count) ? b : model::kOrderSkip;
        }
        out.order = order;
    }

    out.pattern_count = pattern_count;
    Pattern* patterns = nullptr;
    if (pattern_count > 0) {
        patterns = memory::arena_new<Pattern>(mem.resident, pattern_count);
        if (!patterns) return fail("resident memory overflowed (patterns)");
        out.patterns = patterns;
    }

    out.sample_count     = 0; // в файле общего счётчика нет, считается при чтении инструментов
    out.instrument_count = instrument_count;

    Instrument* instruments = nullptr;
    if (instrument_count > 0) {
        instruments = memory::arena_new<Instrument>(mem.resident, instrument_count);
        if (!instruments) return fail("resident memory overflowed (instruments)");
        out.instruments = instruments;
    }

    // --- Паттерны (в файле до инструментов и сэмплов) ---
    PatternCell cells[kMaxChannels];
    uint32_t pos = kFileHeaderOffset + header_size;
    for (uint32_t p = 0; p < pattern_count; ++p) {
        if (!r.seek(pos)) return fail("file truncated inside the pattern header");
        const uint32_t pat_header_len = r.u32();
        r.skip(1); // packing_type, на практике всегда 0
        const uint16_t row_count        = r.u16();
        const uint16_t packed_data_size = r.u16();
        if (!r.ok()) return fail("file truncated inside the pattern header");
        if (pat_header_len < 9) return fail("pattern header shorter than expected (should not happen for version >= 0x0104)");
        if (row_count == 0 || row_count > model::kMaxPatternRows) return fail("pattern row count outside the XM specification range (1..256)");

        const uint32_t data_start = pos + pat_header_len;
        if (!r.seek(data_start)) return fail("file truncated inside pattern data");

        // Паттерн без данных - заданное число пустых строк.
        const char* e = pack_pattern(mem, row_count, channel_count, cells, patterns[p], [&](uint32_t) -> const char* {
            for (uint32_t ch = 0; ch < channel_count; ++ch) {
                cells[ch] = packed_data_size != 0 ? read_cell(r) : PatternCell{};
            }
            return r.ok() ? nullptr : "file truncated inside pattern data";
        });
        if (e) return fail(e);
        patterns[p].channel_count = channel_count;

        pos = data_start + packed_data_size;
    }
    const uint32_t instruments_pos = pos;

    // Паттерны упакованы: зона сэмплов сдвигается вплотную к ним. Паттерн
    // после этого вызова лёг бы поверх сэмплов.
    memory::psram_freeze_track_data(mem.psram);

    // --- Инструменты и сэмплы (после всех паттернов), один проход ---
    // Общего числа сэмплов в файле нет: заголовки сэмплов собираются в
    // буфер сценариев (паттерны упакованы, до первого PCM он свободен),
    // дескрипторы - после цикла. PCM пропускается вперёд по длинам из
    // заголовков, назад загрузчик не ходит.
    uint8_t* hdr_buf = memory::scratch_take(mem.scratch, memory::Scratch::XmSampleHdrs, memory::kPatternPackBufferBytes);
    if (!hdr_buf) return fail("resident memory overflowed (sample headers)");
    auto* all_raw                     = reinterpret_cast<RawSampleHdr*>(hdr_buf);
    constexpr uint32_t kMaxRawSamples = memory::kPatternPackBufferBytes / sizeof(RawSampleHdr);
    static_assert(alignof(RawSampleHdr) <= 8, "the scratch buffer is aligned to 8");
    uint32_t total_samples = 0;
    uint32_t inst_start    = instruments_pos;
    for (uint32_t i = 0; i < instrument_count; ++i) {
        Instrument& ins = instruments[i];
        if (!r.seek(inst_start) || inst_start + kInstrumentHeaderMinBytes > r.size()) {
            return fail("file truncated inside the instrument header");
        }
        const uint32_t inst_size = r.u32();
        r.skip(22 + 1); // name, type
        const uint16_t num_samples = r.u16();
        if (!r.ok() || inst_size < kInstrumentHeaderMinBytes) return fail("instrument header is corrupt");
        const uint32_t sample_headers_pos = inst_start + inst_size;

        if (num_samples == 0) {
            // Инструмент без сэмплов - не "сэмпл 0", иначе его ноты
            // играли бы первый сэмпл файла.
            ins.default_sample_index  = model::kNoSample;
            ins.note_to_sample_ranges = nullptr;
            inst_start                = sample_headers_pos;
            continue;
        }
        if (sample_headers_pos + static_cast<uint64_t>(num_samples) * kSampleHeaderBytes > r.size()) {
            return fail("file truncated inside the instrument sample headers");
        }
        if (total_samples + num_samples > kMaxRawSamples) return fail("file too large for the sample header buffer");
        const uint32_t global_sample_base = total_samples;

        // Расширенный заголовок: карта нот, огибающие, автовибрато; нули, когда
        // заголовок короткий.
        uint8_t local_sample_map[kSampleMapKeys] = {};
        XmAutoVibrato vib;
        const uint32_t instrument_struct_start = inst_start + kInstrumentHeaderMinBytes + kSampleHeaderSizeFieldBytes;
        if (instrument_struct_start + kInstrumentStructBytes <= sample_headers_pos) {
            if (const char* e = read_instrument_extension(r, mem, instrument_struct_start, ins, local_sample_map, vib)) return fail(e);
        }
        ins.pitch_envelope = nullptr; // у XM огибающей питча нет

        // --- Заголовки сэмплов этого инструмента, PCM - подряд за ними ---
        r.seek(sample_headers_pos);
        RawSampleHdr* raw = all_raw + global_sample_base;
        uint32_t pcm_pos  = sample_headers_pos + static_cast<uint32_t>(num_samples) * kSampleHeaderBytes;
        for (uint32_t s = 0; s < num_samples; ++s) {
            uint8_t h[kSampleHeaderBytes];
            r.bytes(h, sizeof(h));
            RawSampleHdr& rs  = raw[s];
            rs                = parse_sample_header(h);
            rs.file_offset    = pcm_pos;
            rs.vib_type       = vib.type;
            rs.vib_sweep      = vib.sweep;
            rs.vib_depth      = vib.depth;
            rs.vib_rate       = vib.rate;
            pcm_pos          += sample_data_bytes(rs.length_bytes, sample_is_adpcm(rs.flags, rs.reserved));
        }
        if (!r.ok()) return fail("file truncated inside the sample headers");

        if (!build_xm_keymap(mem, local_sample_map, num_samples, global_sample_base, ins)) return fail("resident memory overflowed (keymap)");

        total_samples += num_samples;
        inst_start     = pcm_pos;
    }

    // Правила трекера - после инструментов: по ним узнаётся ModPlug под
    // именем FastTracker.
    const bool modplug         = saved_by_modplug(r, hdr, header_size, instruments_pos, instrument_count);
    const bool openmpt         = std::memcmp(tracker_name, "OpenMPT ", 8) == 0;
    const uint32_t mpt_v       = openmpt ? openmpt_version(tracker_name + 8, kTrackerNameBytes - 8) : 0xffffffffu;
    const TrackerRules tracker = modplug ? TrackerRules{false, false, false} : tracker_rules(tracker_name);
    out.pan_law                = tracker.ft2_pan ? model::Song::PanLaw::Ft2Sqrt : model::Song::PanLaw::Linear;
    if (!modplug && mpt_v >= kOpenMptE60Restart) out.flow_mode |= model::kFlowFt2E60Restart;
    if (modplug || mpt_v < kOpenMptFt2PatternLoop) out.flow_mode |= model::kFlowLoopOneAtATime;
    if (!modplug && mpt_v >= kOpenMptFt2Jumps) out.flow_mode |= model::kFlowFt2JumpBeatsLoop;
    if (tracker.ft2) {
        out.quirks |= model::kQuirkXmFt2ArpeggioTable | model::kQuirkXmFt2SeparatePortaMemory | model::kQuirkXmFt2OffsetMemoryOnActivate |
                      model::kQuirkXmFt2PanEnvelopeSustainBug | model::kQuirkXmFt2E60RowClobber | model::kQuirkXmFt2TremoloUsesVibratoPos |
                      model::kQuirkXmFt2ZeroTremorStaysZero;
    }
    const bool ft2_finetune_precision = tracker.ft2_finetune_precision;

    out.sample_count          = static_cast<uint16_t>(total_samples);
    SampleDescriptor* samples = nullptr;
    if (total_samples > 0) {
        samples = memory::arena_new<SampleDescriptor>(mem.resident, total_samples);
        if (!samples) return fail("resident memory overflowed (samples)");
        out.samples = samples;
    }
    for (uint32_t i = 0; i < total_samples; ++i) {
        fill_sample_descriptor(all_raw[i], ft2_finetune_precision, samples[i]);
    }
    // Сырые заголовки переписаны в дескрипторы: место возвращается арене
    // до первого PCM, дальше тот же буфер берёт перепаковка.
    memory::scratch_leave(mem.scratch, memory::Scratch::XmSampleHdrs);

    // PCM - после всех заголовков: кодек по точной сумме страниц и разворот
    // ping-pong петель решаются по всем сэмплам сразу.
    const uint32_t free_pages = memory::psram_free_page_count(mem.psram);
    soundsinth::codec::choose_resident_encoding(out, free_pages);
    soundsinth::codec::unroll_pingpong_loops(out, free_pages, model::LoopUnroll::Xm);
    count_nonresident_samples(out);
    note_source_end(out);
    // metadata_only: PCM вытянет load_sample_pcm() позже, по одному.
    if (metadata_only) return true;
    load_all_sample_pcm(src, mem, out);
    return true;
}

} // namespace soundsinth::tracker::xm
