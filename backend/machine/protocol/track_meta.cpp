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

#include "core/chiptune/chiptune_track.h"
#include "player/load/session_loader.h"
#include "player/state/track.h"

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
// Теги 0x10-0x16 - номера строк GD3 1.00: английское название трека,
// автор, игра, система; дата, кто снял, примечание.
constexpr uint8_t kGd3Field[] = {0, 6, 2, 4, 8, 9, 10};
// Места строк метаданных по порядку: формат, числа, чипы, приёмы, теги, программа, место модуля, строка чипов.
constexpr uint8_t kSlotParams = 1;
constexpr uint8_t kSlotChips  = 2;
constexpr uint8_t kSlotTricks = kSlotChips + soundsinth::vgm::kMaxChips;
constexpr uint8_t kTricks     = 4; // chiptune::kTrick*: SID, цифра, sync-buzzer, пересчёт частоты
constexpr uint8_t kSlotTags   = kSlotTricks + kTricks;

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

struct Record {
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

// Строк чипов перед чипом i журнала: первые чипы пар, выставленные хосту.
uint8_t chip_rows_before(const TrackMeta& t, uint32_t i) {
    const soundsinth::vgm::Info& info = t.vgm->info();
    uint8_t n                         = 0;
    for (uint32_t k = 0; k < i && k < info.count; ++k) {
        n += !info.chips[k].second && ((t.hidden_chips >> k) & 1u) == 0 ? 1 : 0;
    }
    return n;
}

// Строка на месте slot; false - место пусто.
bool record_at(const TrackMeta& t, uint8_t slot, Record& r) {
    r = Record{};
    if (slot == 0) {
        r.kind = kMetaFormat;
        r.len  = 7;
        return true;
    }
    if (slot == kSlotParams) {
#if SOUNDSINTH_WITH_VGM
        // Чип: одно число - частота кадров записи, сотые Гц.
        if (t.klass == kClassChip) {
            if (t.vgm == nullptr || frame_centi(t) == 0) return false;
            r.kind = kMetaParams;
            r.len  = 4;
            return true;
        }
#endif
        if (t.song == nullptr && (t.klass != kClassAudio || t.audio[0] == 0)) return false;
        r.kind = kMetaParams;
        r.len  = t.klass == kClassTracker ? 16 : 12;
        return true;
    }
    if (slot == kSlotLine) {
        if ((r.len = trimmed(t.chip_line, sizeof(t.chip_line))) == 0) return false;
        r.kind  = kMetaChipLine;
        r.bytes = t.chip_line;
        r.cp866 = true;
        return true;
    }
    if (slot == kSlotFound) {
        if ((r.len = trimmed(t.found, sizeof(t.found))) == 0) return false;
        r.kind  = kMetaFound;
        r.bytes = t.found;
        r.cp866 = true;
        return true;
    }
    if (slot == kSlotProgram) {
        if (t.song == nullptr || (r.len = trimmed(t.song->program, sizeof(t.song->program))) == 0) return false;
        r.kind  = kMetaProgram;
        r.bytes = t.song->program;
        return true;
    }
    if (slot < kSlotTricks) {
        const uint32_t i = slot - kSlotChips;
        if (t.vgm == nullptr) {
            if (i != 0 || t.klass == kClassAudio) return false;
            r.kind  = kMetaChip;
            r.len   = kChipBytes;
            r.count = 1;
            return true;
        }
        // Строка на модель чипа: первый чип пары, номер - по порядку первых.
        // Чип, заведённый заранее и ещё не звучавший, не выставляется.
        const soundsinth::vgm::Info& info = t.vgm->info();
        if (i >= info.count || info.chips[i].second || ((t.hidden_chips >> i) & 1u) != 0) return false;
        r.kind  = static_cast<uint8_t>(kMetaChip + chip_rows_before(t, i));
        r.len   = kChipBytes;
        r.chip  = &info.chips[i];
        r.count = 1;
        for (uint32_t k = i + 1; k < info.count; ++k) {
            r.count += info.chips[k].kind == r.chip->kind && info.chips[k].second ? 1 : 0;
        }
        return true;
    }
    if (slot < kSlotTags) {
        // Приём - строка чипа с частотой 0, за строками чипов.
        static constexpr const char* kNames[kTricks] = {"ESID", "DIGI", "SYNCBUZZER", "RECALC"};
        const uint32_t i                             = slot - kSlotTricks;
        // RECALC строкой чипа не идёт: он - скобки в строке 0x19.
        if (t.vgm == nullptr || i == 3 || ((t.shown_tricks >> i) & 1u) == 0) return false;
        uint8_t n = chip_rows_before(t, soundsinth::vgm::kMaxChips);
        for (uint32_t k = 0; k < i; ++k) {
            n += (t.shown_tricks >> k) & 1u;
        }
        if (n >= 16) return false;
        r.kind  = static_cast<uint8_t>(kMetaChip + n);
        r.len   = kChipBytes;
        r.trick = kNames[i];
        r.count = 1;
        return true;
    }
    if (t.klass == kClassAudio) {
        const uint32_t i = slot - kSlotTags;
        if (i >= kTextTags || t.text[i] == nullptr || (r.len = trimmed(t.text[i], kTextMax)) == 0) return false;
        r.kind  = static_cast<uint8_t>(kMetaTagFirst + i);
        r.bytes = t.text[i];
        r.cp866 = true;
        return true;
    }
    if (t.vgm == nullptr) {
        if (t.song == nullptr || slot != kSlotTags || (r.len = trimmed(t.song->title, sizeof(t.song->title))) == 0) return false;
        r.kind  = kMetaTagFirst;
        r.bytes = t.song->title;
        return true;
    }
#if SOUNDSINTH_WITH_VGM
    uint32_t units = 0;
    if (!t.vgm->tag_field(kGd3Field[slot - kSlotTags], &r.text, &units)) return false;
    r.kind = static_cast<uint8_t>(kMetaTagFirst + slot - kSlotTags);
    r.len  = units < kTextMax ? units : kTextMax;
    return true;
#else
    return false; // журналов VGM в сборке нет: t.vgm всегда пуст
#endif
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
    if (r.kind == kMetaFormat) {
        std::memcpy(out, t.format, sizeof(t.format));
        out[4] = t.klass;
        out[5] = static_cast<uint8_t>(t.version);
        out[6] = static_cast<uint8_t>(t.version >> 8);
        return;
    }
    if (r.kind == kMetaParams) {
        for (uint32_t i = 0; i < n / 4; ++i) {
            put_bcd32(out + 4 * i, param(t, i));
        }
        return;
    }
    if (r.bytes != nullptr) {
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t c = static_cast<uint8_t>(r.bytes[offset + i]);
            out[i]          = r.cp866 ? c : cp866_from_cp437(c);
        }
        return;
    }
    if (r.trick != nullptr) {
        std::strncpy(reinterpret_cast<char*>(out), r.trick, kNameBytes);
        put_bcd32(out + kNameBytes, 0u); // у приёма частоты нет
        out[kNameBytes + 4] = r.count;
        return;
    }
    if (r.text == nullptr) {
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
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t* u = r.text + 2u * (offset + i);
        out[i]           = cp866(static_cast<uint16_t>(u[0] | u[1] << 8));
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
// Частота в МГц: до 3 знаков после точки, без нулей в конце ("1.75", "2").
void put_mhz(char*& d, char* end, uint32_t hz) {
    char b[16];
    std::snprintf(b, sizeof(b), "%lu.%03lu", static_cast<unsigned long>(hz / 1000000u), static_cast<unsigned long>(hz % 1000000u / 1000u));
    char* e = b + std::strlen(b);
    while (e[-1] == 0x30) {
        --e;
    }
    if (e[-1] == 0x2E) --e;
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
        if (c.second || ((t.hidden_chips >> i) & 1u) != 0) continue;
        uint32_t n = 1;
        for (uint32_t k = i + 1; k < info.count; ++k) {
            n += info.chips[k].kind == c.kind && info.chips[k].second ? 1u : 0u;
        }
        if (d != t.chip_line) put("  ");
        if (n > 1) {
            const char x[] = {static_cast<char>(0x30 + n), 0x58, 0};
            put(x);
        }
        put(soundsinth::vgm::part_name(c));
        if (c.kind == soundsinth::vgm::Chip::Beeper || c.kind == soundsinth::vgm::Chip::SteDma || c.clock == 0) continue;
        put(" - ");
        put_mhz(d, end, c.clock);
        if (first && t.origin_hz != 0 && (t.shown_tricks & 8u) != 0) {
            put(" (");
            put_mhz(d, end, t.origin_hz);
            put(")");
        }
        first = false;
    }
    static constexpr const char* kTrickNames[] = {"ESID", "DIGI", "SYNCBUZZER"};
    for (uint32_t b = 0; b < 3; ++b) {
        if (((t.shown_tricks >> b) & 1u) == 0) continue;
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
#else
    (void)t;
#endif
}

// Метаданные текущего трека - user у track_meta_frame.
TrackMeta s_track_meta;

} // namespace

SOUNDSINTH_NOINLINE void publish_track_meta(HostProtocol& host, player::load::TrackFormat format, const soundsinth::vgm::Player* track,
                                            const soundsinth::mp3::Track* mp3_track, const soundsinth::chiptune::Track* chip_track) {
    // По порядку player::load::TrackFormat.
    static constexpr char kTags[][4] = {{}, {'M', 'I', 'D'}, {'I', 'T'}, {'X', 'M'}, {'S', '3', 'M'}, {'M', 'O', 'D'}, {'V', 'G', 'M'}, {'M', 'P', '3'}, {}};
    static_assert(sizeof(kTags) / sizeof(kTags[0]) == static_cast<uint8_t>(player::load::TrackFormat::Chiptune) + 1u, "a tag for every track format");
#if SOUNDSINTH_WITH_MP3
    static_assert(kTextTags == soundsinth::mp3::kTags, "the MP3 tags fill the text tag slots");
#endif
    // У модуля трекера чипа метка - его формата (PT3, COP), её даёт загрузчик.
    std::memcpy(s_track_meta.format, chip_track != nullptr ? chip_track->format : kTags[static_cast<uint8_t>(format)], sizeof(s_track_meta.format));
    const bool chip      = format == player::load::TrackFormat::Vgm || format == player::load::TrackFormat::Chiptune;
    s_track_meta.klass   = chip                                        ? kClassChip
                           : format == player::load::TrackFormat::Midi ? kClassMidi
                           : format == player::load::TrackFormat::Mp3  ? kClassAudio
                                                                       : kClassTracker;
    s_track_meta.version = chip_track != nullptr  ? chip_track->version
                           : track != nullptr     ? static_cast<uint16_t>(track->info().version)
                           : mp3_track != nullptr ? 0
                                                  : player::state::g_song.format_version;
    s_track_meta.vgm     = track;
    s_track_meta.song    = track != nullptr || mp3_track != nullptr ? nullptr : &player::state::g_song;
#if SOUNDSINTH_WITH_MP3
    for (uint32_t i = 0; i < kTextTags; ++i) {
        s_track_meta.text[i] = mp3_track != nullptr ? mp3_track->tags[i] : nullptr;
    }
    s_track_meta.audio[0] = mp3_track != nullptr ? mp3_track->kbps : 0;
    s_track_meta.audio[1] = mp3_track != nullptr ? mp3_track->first.hz : 0;
    s_track_meta.audio[2] = mp3_track != nullptr ? mp3_track->first.channels : 0;
#else
    for (uint32_t i = 0; i < kTextTags; ++i) {
        s_track_meta.text[i] = nullptr;
    }
    for (uint32_t& a : s_track_meta.audio) {
        a = 0;
    }
#endif
    // Модуль чипа не с начала файла или распакован - где он: смещение
    // шестнадцатеричное, как пишут на Спектруме.
    s_track_meta.found[0] = 0;
    if (chip_track != nullptr && (chip_track->at != 0 || chip_track->packer != nullptr)) {
        std::snprintf(s_track_meta.found, sizeof(s_track_meta.found), "AT #%lX%s%.20s", static_cast<unsigned long>(chip_track->at),
                      chip_track->packer != nullptr ? ", PACKED BY " : "", chip_track->packer != nullptr ? chip_track->packer : "");
    }
    s_track_meta.tricks         = chip_track != nullptr ? chip_track->tricks : nullptr;
    s_track_meta.origin_hz      = chip_track != nullptr ? chip_track->origin_hz : 0u;
    s_track_meta.frame_centi_hz = chip_track != nullptr ? chip_track->frame_centi_hz : 0u;
    // Известное к выставлению (отметка RECALC) - сразу, без досылки.
    s_track_meta.shown_tricks = s_track_meta.tricks != nullptr ? s_track_meta.tricks->load(std::memory_order_relaxed) & ((1u << kTricks) - 1u) : 0u;
    s_track_meta.hidden_chips = 0;
#if SOUNDSINTH_WITH_VGM
    for (uint32_t i = 0; track != nullptr && i < track->info().count; ++i) {
        s_track_meta.hidden_chips |= track->shown(i) ? 0u : 1u << i;
    }
#endif
    compose_chip_line(s_track_meta);
    host.set_track_meta(&track_meta_frame, &s_track_meta);
}

void refresh_track_meta(HostProtocol& host) {
#if SOUNDSINTH_WITH_VGM
    TrackMeta& t = s_track_meta;
    if (t.vgm == nullptr || t.klass != kClassChip) return;
    uint32_t chips = 0;
    for (uint32_t i = 0; i < t.vgm->info().count; ++i) {
        chips |= t.vgm->shown(i) ? 0u : 1u << i;
    }
    const uint32_t tricks = t.tricks != nullptr ? t.tricks->load(std::memory_order_relaxed) & ((1u << kTricks) - 1u) : 0u;
    if (chips == t.hidden_chips && tricks == t.shown_tricks) return;
    t.hidden_chips = chips;
    t.shown_tricks = tricks;
    compose_chip_line(t);
    debug_logf("meta: found during play, sent again: hidden chips %" PRIx32 ", tricks %" PRIx32 "\n", chips, tricks);
    host.set_track_meta(&track_meta_frame, &t);
#else
    (void)host;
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
