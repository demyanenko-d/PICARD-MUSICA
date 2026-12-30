// SPDX-License-Identifier: MIT
#include "machine/protocol/track_meta.h"

#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "platform/compiler.h"
#include "platform/log.h"

#include "util/cp866.h"

#include "core/sample_rate.h"
#include "core/model/song.h"
#include "core/vgm/vgm.h"
#include "core/vgm/vgm_format.h"

#include "core/chiptune/chiptune_track.h"
#include "player/load/session_loader.h"

#include "machine/hal/host_link.h"
#if SOUNDSINTH_WITH_MP3
#include "core/mp3/mp3_track.h"
#endif

namespace machine::protocol {

using util::cp866;
using util::cp866_from_cp437;

namespace {

constexpr uint32_t kChunkBytes = 16;
constexpr uint32_t kTextMax    = 256; // 16 блоков: номера 0..E, последний - F
constexpr uint32_t kChipBytes  = 16;
constexpr uint32_t kNameBytes  = 11;
// Теги 0x10-0x16 - строки GD3 1.00 по порядку.
using namespace soundsinth::vgm::fmt;
constexpr uint8_t kGd3Field[] = {kGd3Title, kGd3Author, kGd3Game, kGd3System, kGd3Date, kGd3Ripper, kGd3Notes};
// Места строк метаданных по порядку: формат, числа, чипы, приёмы, теги, программа, место модуля, строка чипов.
constexpr uint8_t kSlotParams = 1;
constexpr uint8_t kSlotChips  = 2;
constexpr uint8_t kSlotTricks = kSlotChips + soundsinth::vgm::kMaxChips;
constexpr uint8_t kTricks     = 5; // chiptune::kTrick*: SID, цифра, sync-buzzer, пересчёт частоты, динамик
constexpr uint32_t kTrickMask = (1u << kTricks) - 1u;
// Пересчёт частоты (RECALC) строкой чипа не идёт: он - скобки в строке чипов.
constexpr uint32_t kTrickRecalcIndex = 3;
static_assert((1u << kTrickRecalcIndex) == soundsinth::chiptune::kTrickRecalc, "RECALC is the fourth trick bit");
constexpr const char* kTrickNames[kTricks] = {"ESID", "DIGI", "SYNCBUZZER", "RECALC", "SPEAKER"};
constexpr uint32_t kMidiBankTag            = 3; // банк .mid - на месте системы, 0x13
constexpr uint8_t kSlotTags                = kSlotTricks + kTricks;

#if SOUNDSINTH_WITH_VGM
// Частота кадров записи, сотые Гц: машины трека (48.83 у Пентагона) или
// целая из заголовка VGM; 0 - нет.
uint32_t frame_centi(const TrackMeta& t) {
    return t.frame_centi_hz != 0 ? t.frame_centi_hz : t.vgm->info().rate * 100u;
}
#endif
constexpr uint8_t kSlotProgram = kSlotTags + sizeof(kGd3Field);
constexpr uint8_t kSlotFound   = kSlotProgram + 1;
constexpr uint8_t kSlotLine    = kSlotFound + 1;
constexpr uint8_t kSlots       = kSlotLine + 1;
// Строки до тегов - по блоку, тег и программа - до 16 блоков.
static_assert(kSlotTags + (kSlots - kSlotTags) * (kTextMax / kChunkBytes) <= 256, "the frame number fits a byte");

// Откуда берутся байты строки.
enum class Src : uint8_t {
    Format, // формат, класс, версия
    Params, // числа формата BCD
    Bytes,  // строка 8 бит
    Trick,  // приём - строка чипа с частотой 0
    Chip,   // чип журнала или "MUSICA"
    Text,   // тег GD3, UTF-16LE
};

struct Record {
    Src src;
    uint8_t kind;
    uint32_t len;
    const soundsinth::vgm::ChipSpec* chip; // nullptr у чипа "MUSICA"
    uint8_t count;                         // одинаковых чипов
    const uint8_t* text;                   // UTF-16LE
    const char* bytes;                     // 8 бит: CP437 трекеров, ASCII .mid
    const char* trick;                     // приём - строка чипа с частотой 0
    bool cp866;                            // bytes уже в CP866
};

// Длина строки без '\0' и пробелов в конце.
uint32_t trimmed(const char* s, uint32_t max) {
    uint32_t n = 0;
    while (n < max && s[n] != '\0') {
        ++n;
    }
    while (n > 0 && s[n - 1] == ' ') {
        --n;
    }
    return n;
}

// У чипа i журнала своя строка: первый чип пары, выставленный хосту.
bool chip_row_shown(const TrackMeta& t, uint32_t i) {
    return !t.vgm->info().chips[i].second && ((t.hidden_chips >> i) & 1u) == 0;
}

// Чипов того же вида в паре с чипом i (вторые за ним), считая его.
uint32_t same_kind_count(const soundsinth::vgm::Info& info, uint32_t i) {
    uint32_t n = 1;
    for (uint32_t k = i + 1; k < info.count; ++k) {
        n += info.chips[k].kind == info.chips[i].kind && info.chips[k].second ? 1u : 0u;
    }
    return n;
}

// Строк чипов перед чипом i журнала.
uint8_t chip_rows_before(const TrackMeta& t, uint32_t i) {
    const soundsinth::vgm::Info& info = t.vgm->info();
    uint8_t n                         = 0;
    for (uint32_t k = 0; k < i && k < info.count; ++k) {
        n += chip_row_shown(t, k) ? 1 : 0;
    }
    return n;
}

// Строка 8 бит s (до max знаков) видом kind; пустая - false.
bool bytes_record(Record& r, uint8_t kind, const char* s, uint32_t max, bool cp866) {
    r.len = trimmed(s, max);
    if (r.len == 0) return false;
    r.src   = Src::Bytes;
    r.kind  = kind;
    r.bytes = s;
    r.cp866 = cp866;
    return true;
}

bool params_record(const TrackMeta& t, Record& r) {
#if SOUNDSINTH_WITH_VGM
    // Чип: одно число - частота кадров записи, сотые Гц.
    if (t.klass == kClassChip) {
        if (t.vgm == nullptr || frame_centi(t) == 0) return false;
        r.src  = Src::Params;
        r.kind = kMetaParams;
        r.len  = 4;
        return true;
    }
#endif
    if (t.song == nullptr && (t.klass != kClassAudio || t.audio[0] == 0)) return false;
    r.src  = Src::Params;
    r.kind = kMetaParams;
    r.len  = t.klass == kClassTracker ? 16 : 12;
    return true;
}

// Строка чипа i журнала; без журнала - одна строка "MUSICA".
bool chip_record(const TrackMeta& t, uint32_t i, Record& r) {
    r.src   = Src::Chip;
    r.len   = kChipBytes;
    r.count = 1;
    if (t.vgm == nullptr) {
        if (i != 0 || t.klass == kClassAudio) return false;
        r.kind = kMetaChip;
        return true;
    }
    // Строка на модель чипа: первый чип пары, номер - по порядку первых.
    // Чип, заведённый заранее и ещё не звучавший, не выставляется.
    const soundsinth::vgm::Info& info = t.vgm->info();
    if (i >= info.count || !chip_row_shown(t, i)) return false;
    r.kind  = static_cast<uint8_t>(kMetaChip + chip_rows_before(t, i));
    r.chip  = &info.chips[i];
    r.count = static_cast<uint8_t>(same_kind_count(info, i));
    return true;
}

// Приём i - строка чипа с частотой 0, за строками чипов.
bool trick_record(const TrackMeta& t, uint32_t i, Record& r) {
    if (t.vgm == nullptr || i == kTrickRecalcIndex || ((t.shown_tricks >> i) & 1u) == 0) return false;
    uint8_t n = chip_rows_before(t, soundsinth::vgm::kMaxChips);
    for (uint32_t k = 0; k < i; ++k) {
        n += (t.shown_tricks >> k) & 1u;
    }
    if (n >= 16) return false;
    r.src   = Src::Trick;
    r.kind  = static_cast<uint8_t>(kMetaChip + n);
    r.len   = kChipBytes;
    r.trick = kTrickNames[i];
    r.count = 1;
    return true;
}

// Тег i: у MP3 - свои строки, у трекера и .mid - название, у журнала - GD3.
bool tag_record(const TrackMeta& t, uint32_t i, Record& r) {
    if (t.klass == kClassAudio) {
        if (i >= kTextTags || t.text[i] == nullptr) return false;
        return bytes_record(r, static_cast<uint8_t>(kMetaTagFirst + i), t.text[i], kTextMax, true);
    }
    if (t.vgm == nullptr) {
        if (t.klass == kClassMidi && i == kMidiBankTag) return bytes_record(r, static_cast<uint8_t>(kMetaTagFirst + i), t.found, sizeof(t.found), false);
        if (t.song == nullptr || i != 0) return false;
        return bytes_record(r, kMetaTagFirst, t.song->title, sizeof(t.song->title), false);
    }
#if SOUNDSINTH_WITH_VGM
    uint32_t units = 0;
    if (!t.vgm->tag_field(kGd3Field[i], &r.text, &units)) return false;
    r.src  = Src::Text;
    r.kind = static_cast<uint8_t>(kMetaTagFirst + i);
    r.len  = units < kTextMax ? units : kTextMax;
    return true;
#else
    return false; // журналов VGM в сборке нет: t.vgm всегда пуст
#endif
}

// Строка на месте slot; false - место пусто.
bool record_at(const TrackMeta& t, uint8_t slot, Record& r) {
    r = Record{};
    if (slot == 0) {
        r.src  = Src::Format;
        r.kind = kMetaFormat;
        r.len  = 7;
        return true;
    }
    if (slot == kSlotParams) return params_record(t, r);
    if (slot >= kSlotFound && t.klass == kClassMidi) return false; // found и chip_line - под строки 0x13 и 0x17
    if (slot == kSlotLine) return bytes_record(r, kMetaChipLine, t.chip_line, sizeof(t.chip_line), true);
    if (slot == kSlotFound) return bytes_record(r, kMetaFound, t.found, sizeof(t.found), true);
    if (slot == kSlotProgram && t.klass == kClassMidi) return bytes_record(r, kMetaProgram, t.chip_line, sizeof(t.chip_line), true);
    if (slot == kSlotProgram) return t.song != nullptr && bytes_record(r, kMetaProgram, t.song->program, sizeof(t.song->program), false);
    if (slot < kSlotTricks) return chip_record(t, slot - kSlotChips, r);
    if (slot < kSlotTags) return trick_record(t, slot - kSlotTricks, r);
    return tag_record(t, slot - kSlotTags, r);
}

// Следующая непустая строка с места slot; false - строк больше нет.
bool next_record(const TrackMeta& t, uint8_t& slot, Record& r) {
    while (slot < kSlots) {
        if (record_at(t, slot++, r)) return true;
    }
    return false;
}

void put_bcd32(uint8_t* p, uint32_t v) {
    for (uint32_t i = 0; i < 4; ++i, v /= 100u) {
        p[i] = static_cast<uint8_t>((v / 10u % 10u) << 4 | v % 10u);
    }
}

// Число формата номер i: у MP3 - свои, у трекера и .mid - из Song.
uint32_t param(const TrackMeta& t, uint32_t i) {
    if (t.klass == kClassAudio) return t.audio[i];
#if SOUNDSINTH_WITH_VGM
    if (t.klass == kClassChip) return frame_centi(t);
#endif
    const soundsinth::model::Song& s = *t.song;
    if (t.klass == kClassMidi) return s.midi_header[i];
    const uint32_t tracker[] = {s.channel_count, s.default_speed, s.default_tempo, s.order_count};
    return tracker[i];
}

// Байты строки с offset по n в out.
void fill(const TrackMeta& t, const Record& r, uint32_t offset, uint32_t n, uint8_t* out) {
    switch (r.src) {
        case Src::Format:
            std::memcpy(out, t.format, sizeof(t.format));
            out[4] = t.klass;
            out[5] = static_cast<uint8_t>(t.version);
            out[6] = static_cast<uint8_t>(t.version >> 8);
            return;
        case Src::Params:
            for (uint32_t i = 0; i < n / 4; ++i) {
                put_bcd32(out + 4 * i, param(t, i));
            }
            return;
        case Src::Bytes:
            for (uint32_t i = 0; i < n; ++i) {
                const uint8_t c = static_cast<uint8_t>(r.bytes[offset + i]);
                out[i]          = r.cp866 ? c : cp866_from_cp437(c);
            }
            return;
        case Src::Trick:
            std::strncpy(reinterpret_cast<char*>(out), r.trick, kNameBytes);
            put_bcd32(out + kNameBytes, 0u); // у приёма частоты нет
            out[kNameBytes + 4] = r.count;
            return;
        case Src::Chip: {
#if SOUNDSINTH_WITH_VGM
            const char* name = r.chip != nullptr ? soundsinth::vgm::part_name(*r.chip) : "MUSICA";
#else
            const char* name = "MUSICA"; // журналов VGM в сборке нет
#endif
            std::strncpy(reinterpret_cast<char*>(out), name, kNameBytes);
            put_bcd32(out + kNameBytes, r.chip != nullptr ? r.chip->clock : soundsinth::kSampleRateHz);
            out[kNameBytes + 4] = r.count;
            return;
        }
        case Src::Text:
            for (uint32_t i = 0; i < n; ++i) {
                const uint8_t* u = r.text + 2u * (offset + i);
                out[i]           = cp866(static_cast<uint16_t>(u[0] | u[1] << 8));
            }
            return;
    }
}

} // namespace

bool track_meta_frame(void* user, uint8_t frame, uint8_t (&out)[HostProtocol::kTrackMetaBytes]) {
    const TrackMeta& t = *static_cast<const TrackMeta*>(user);
    uint8_t slot       = 0;
    Record r{};
    uint32_t chunk = frame;
    for (;;) {
        if (!next_record(t, slot, r)) return false;
        const uint32_t chunks = (r.len + kChunkBytes - 1) / kChunkBytes;
        if (chunk < chunks) break;
        chunk -= chunks;
    }
    const uint32_t offset = chunk * kChunkBytes;
    const uint32_t n      = r.len - offset < kChunkBytes ? r.len - offset : kChunkBytes;
    const bool last_chunk = offset + n == r.len;
    Record rest{};
    const bool last = last_chunk && !next_record(t, slot, rest);
    std::memset(out, 0, sizeof(out));
    out[0] = static_cast<uint8_t>(r.kind | (last ? HostProtocol::kTrackMetaLast : 0u));
    out[1] = static_cast<uint8_t>((last_chunk ? 0xf0u : chunk << 4) | (n - 1u));
    fill(t, r, offset, n, out + 2);
    return true;
}

namespace {

#if SOUNDSINTH_WITH_VGM
// Чипы журнала, ещё не выставленные хосту: заведённые заранее и не звучавшие.
uint32_t hidden_chip_mask(const soundsinth::vgm::Player& p) {
    uint32_t mask = 0;
    for (uint32_t i = 0; i < p.info().count; ++i) {
        mask |= p.shown(i) ? 0u : 1u << i;
    }
    return mask;
}

// Частота в МГц: до 3 знаков после точки, без нулей в конце ("1.75", "2").
void put_mhz(char*& d, char* end, uint32_t hz) {
    char b[16];
    std::snprintf(b, sizeof(b), "%lu.%03lu", static_cast<unsigned long>(hz / 1000000u), static_cast<unsigned long>(hz % 1000000u / 1000u));
    char* e = b + std::strlen(b);
    while (e[-1] == '0') {
        --e;
    }
    if (e[-1] == '.') --e;
    for (const char* p = b; p < e && d < end; ++p) {
        *d++ = *p;
    }
    for (const char* p = "MHZ"; *p != 0 && d < end; ++p) {
        *d++ = *p;
    }
}
#endif

// Строка 0x19 из снимка: "YM2149 - 1.773MHZ (2MHZ)  ESID  FR - 50HZ" - чипы
// по модели (заведённые заранее - если зазвучали), у бипера и DMA STE без частоты;
// пересчитанная частота (RECALC) - с частотой источника в скобках; приёмы;
// частота кадров записи.
void compose_chip_line(TrackMeta& t) {
    t.chip_line[0] = 0;
#if SOUNDSINTH_WITH_VGM
    if (t.vgm == nullptr || t.klass != kClassChip) return;
    char* d         = t.chip_line;
    char* const end = t.chip_line + sizeof(t.chip_line) - 1;
    auto put        = [&](const char* s) {
        for (; *s != 0 && d < end; ++s) {
            *d++ = *s;
        }
    };
    const soundsinth::vgm::Info& info = t.vgm->info();
    bool first                        = true;
    for (uint32_t i = 0; i < info.count; ++i) {
        const soundsinth::vgm::ChipSpec& c = info.chips[i];
        if (!chip_row_shown(t, i)) continue;
        const uint32_t n = same_kind_count(info, i);
        if (d != t.chip_line) put("  ");
        if (n > 1) {
            const char x[] = {static_cast<char>('0' + n), 'X', 0};
            put(x);
        }
        put(soundsinth::vgm::part_name(c));
        if (c.kind == soundsinth::vgm::Chip::Beeper || c.kind == soundsinth::vgm::Chip::SteDma || c.clock == 0) continue;
        put(" - ");
        put_mhz(d, end, c.clock);
        if (first && t.origin_hz != 0 && (t.shown_tricks & soundsinth::chiptune::kTrickRecalc) != 0) {
            put(" (");
            put_mhz(d, end, t.origin_hz);
            put(")");
        }
        first = false;
    }
    for (uint32_t b = 0; b < kTricks; ++b) {
        if (b == kTrickRecalcIndex || ((t.shown_tricks >> b) & 1u) == 0) continue;
        put("  ");
        put(kTrickNames[b]);
    }
    if (const uint32_t fr_centi = frame_centi(t); fr_centi != 0) {
        // Сотые - только если есть: 50HZ, 48.83HZ.
        char fr[24];
        if (fr_centi % 100u == 0) {
            std::snprintf(fr, sizeof(fr), "  FR - %luHZ", static_cast<unsigned long>(fr_centi / 100u));
        } else {
            std::snprintf(fr, sizeof(fr), "  FR - %lu.%02luHZ", static_cast<unsigned long>(fr_centi / 100u), static_cast<unsigned long>(fr_centi % 100u));
        }
        put(fr);
    }
    *d = 0;
#endif
}

// Строка 0x17 у .mid: стандарт файла и расширения, которые в нём звучат.
void compose_midi_line(TrackMeta& t) {
    using soundsinth::model::MidiStandard;
    static constexpr const char* kStandards[] = {"", " GM", " GM2", " GS", " XG"};
    static_assert(sizeof(kStandards) / sizeof(kStandards[0]) == static_cast<uint32_t>(MidiStandard::Count), "a name for every MIDI standard");
    // По порядку разрядов model::MidiUse.
    static constexpr const char* kUses[] = {" REVERB", " CHORUS", " FILTER", " BANKS", " SFX", " GLIDE", " ECHO"};
    static_assert(sizeof(kUses) / sizeof(kUses[0]) == soundsinth::model::kMidiUses, "a name for every MidiUse bit");
    static_assert(sizeof("MIDI SSB GM2 REVERB CHORUS FILTER BANKS SFX GLIDE ECHO") <= sizeof(t.chip_line), "the longest line fits");
    const bool external = t.song->midi_bank_external;
    // t уже обнулён - конец строки на месте.
    char* d         = t.chip_line;
    char* const end = d + sizeof(t.chip_line) - 1;
    const auto put  = [&](const char* s) {
        while (*s != 0 && d < end) {
            *d++ = *s++;
        }
    };
    put(external ? "MIDI SSB" : "MIDI");
    put(kStandards[static_cast<uint32_t>(t.song->midi_standard)]);
    for (uint32_t i = 0; i < soundsinth::model::kMidiUses; ++i) {
        if ((t.song->midi_used >> i) & 1u) put(kUses[i]);
    }
    if (t.song->midi_bank == nullptr) return;
    const uint32_t n = trimmed(t.song->midi_bank, soundsinth::model::Song::kMidiBankName);
    std::snprintf(t.found, sizeof(t.found), "%.*s%s", static_cast<int>(n), t.song->midi_bank, external ? " (SSB)" : " (FLASH)");
}

// Метаданные текущего трека - user у track_meta_frame.
TrackMeta s_track_meta;

uint8_t klass_of(player::load::TrackFormat f) {
    switch (f) {
        case player::load::TrackFormat::Vgm:
        case player::load::TrackFormat::Chiptune:
            return kClassChip;
        case player::load::TrackFormat::Midi:
            return kClassMidi;
        case player::load::TrackFormat::Mp3:
            return kClassAudio;
        default:
            return kClassTracker;
    }
}

} // namespace

SOUNDSINTH_NOINLINE void publish_track_meta(HostProtocol& host, player::load::TrackFormat format, const soundsinth::model::Song* song,
                                            const soundsinth::vgm::Player* track, [[maybe_unused]] const soundsinth::mp3::Track* mp3_track,
                                            const soundsinth::chiptune::Track* chip_track) {
    // По порядку player::load::TrackFormat.
    static constexpr char kTags[][4] = {{}, {'M', 'I', 'D'}, {'I', 'T'}, {'X', 'M'}, {'S', '3', 'M'}, {'M', 'O', 'D'}, {'V', 'G', 'M'}, {'M', 'P', '3'}, {}};
    static_assert(sizeof(kTags) / sizeof(kTags[0]) == static_cast<uint8_t>(player::load::TrackFormat::Chiptune) + 1u, "a tag for every track format");
#if SOUNDSINTH_WITH_MP3
    static_assert(kTextTags == soundsinth::mp3::kTags, "the MP3 tags fill the text tag slots");
#endif
    // Прошлый трек снят с хоста (set_track_meta(nullptr) в начале сессии):
    // запись заново целиком.
    s_track_meta = TrackMeta{};
    TrackMeta& m = s_track_meta;
    // У модуля трекера чипа метка - его формата (PT3, COP), её даёт загрузчик.
    std::memcpy(m.format, chip_track != nullptr ? chip_track->format : kTags[static_cast<uint8_t>(format)], sizeof(m.format));
    m.klass   = klass_of(format);
    m.version = chip_track != nullptr ? chip_track->version
                : track != nullptr    ? static_cast<uint16_t>(track->info().version)
                : song != nullptr     ? song->format_version
                                      : 0;
    m.vgm     = track;
    m.song    = song;
#if SOUNDSINTH_WITH_MP3
    if (mp3_track != nullptr) {
        for (uint32_t i = 0; i < kTextTags; ++i) {
            m.text[i] = mp3_track->tags[i];
        }
        m.audio[0] = mp3_track->kbps;
        m.audio[1] = mp3_track->first.hz;
        m.audio[2] = mp3_track->first.channels;
    }
#endif
    if (chip_track != nullptr) {
        // Модуль чипа не с начала файла или распакован - где он: смещение
        // шестнадцатеричное, как пишут на Спектруме.
        if (chip_track->at != 0 || chip_track->packer != nullptr) {
            std::snprintf(m.found, sizeof(m.found), "AT #%lX%s%.20s", static_cast<unsigned long>(chip_track->at),
                          chip_track->packer != nullptr ? ", PACKED BY " : "", chip_track->packer != nullptr ? chip_track->packer : "");
        }
        m.tricks         = chip_track->tricks;
        m.origin_hz      = chip_track->origin_hz;
        m.frame_centi_hz = chip_track->frame_centi_hz;
    }
    // Известное к выставлению (отметка RECALC) - сразу, без досылки.
    m.shown_tricks = m.tricks != nullptr ? m.tricks->load(std::memory_order_relaxed) & kTrickMask : 0u;
#if SOUNDSINTH_WITH_VGM
    if (track != nullptr) m.hidden_chips = hidden_chip_mask(*track);
#endif
    compose_chip_line(m);
    if (m.klass == kClassMidi && song != nullptr) compose_midi_line(m);
    host.set_track_meta(&track_meta_frame, &m);
}

void refresh_track_meta([[maybe_unused]] HostProtocol& host) {
#if SOUNDSINTH_WITH_VGM
    TrackMeta& t = s_track_meta;
    if (t.vgm == nullptr || t.klass != kClassChip) return;
    const uint32_t chips  = hidden_chip_mask(*t.vgm);
    const uint32_t tricks = t.tricks != nullptr ? t.tricks->load(std::memory_order_relaxed) & kTrickMask : 0u;
    if (chips == t.hidden_chips && tricks == t.shown_tricks) return;
    t.hidden_chips = chips;
    t.shown_tricks = tricks;
    compose_chip_line(t);
    debug_logf("meta: found during play, sent again: hidden chips %" PRIx32 ", tricks %" PRIx32 "\n", chips, tricks);
    host.set_track_meta(&track_meta_frame, &t);
#endif
}

void publish_file_info(uint32_t total_frames, const soundsinth::model::Song& song) {
    // Ноль - длительность неизвестна: проход длительности не влез в память
    // трека. Хост в этом случае рисует прочерки, а 00:00 он прочитал бы как
    // пустой трек.
    const uint32_t sec = total_frames / soundsinth::kSampleRateHz;
    const uint8_t mm   = total_frames != 0 ? static_cast<uint8_t>((sec / 60u) % 100u) : HostProtocol::kTimeUnknown;
    const uint8_t ss   = total_frames != 0 ? static_cast<uint8_t>(sec % 60u) : HostProtocol::kTimeUnknown;
    hal::host_set_file_info(mm, ss, song.sample_count, song.pattern_count, song.instrument_count);
}

} // namespace machine::protocol
