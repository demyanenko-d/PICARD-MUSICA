// SPDX-License-Identifier: MIT
#include "core/mp3/mp3_track.h"

#include <cinttypes>
#include <cstring>

#include "platform/compiler.h"
#include "platform/log.h"
#include "util/cp866.h"
#include "util/le_bytes.h"

#include "core/memory/arena.h"
#include "core/memory/psram_store.h"

namespace soundsinth::mp3 {

using soundsinth::io::ByteSource;

namespace {

// Байт текста тега на чтение: 63 символа UTF-16 с меткой порядка или UTF-8
// по два байта и байт кодировки.
constexpr uint32_t kTextRead = 2u * kTagBytes + 4u;
// Кадров тега, которые плата просматривает.
constexpr uint32_t kFramesMax = 64;
// Пополнение раз в время звучания куска / 1.25: микросекунд в секунде / 1.25.
constexpr uint32_t kFeedUsPerSecond = 800000u;

// Место тега - место метаданных 0x10 + номер.
enum TagSlot : int { kTagTitle, kTagArtist, kTagAlbum, kTagSystem, kTagYear, kTagNone = -1 };

// Байт кодировки текста кадра ID3v2.
enum Id3Text : uint8_t { kId3Latin1, kId3Utf16Bom, kId3Utf16Be, kId3Utf8 };

using util::be24;
using util::be32;

bool read_at(ByteSource src, uint32_t at, void* dst, uint32_t n) {
    return src.seek(src.self, at) && src.read(src.self, dst, n) == n;
}

// Байт кодировки 0 - CP1251, как его пишут программы с русской раскладкой:
// А-я, Ё и ё - кириллица, прочее выше ASCII - '?'.
uint16_t from_cp1251(uint8_t c) {
    if (c >= 0xc0u) return static_cast<uint16_t>(0x410u + (c - 0xc0u));
    if (c == 0xa8u) return 0x401;
    if (c == 0xb8u) return 0x451;
    return c < 0x80u ? c : '?';
}

// Текст кадра (байт кодировки, затем строка) в CP866 с нулём в конце,
// пробелы в конце отброшены.
void put_text(const uint8_t* p, uint32_t n, char* out) {
    uint32_t o = 0;
    auto put   = [&](uint16_t unit) {
        if (o + 1 < kTagBytes) out[o++] = static_cast<char>(util::cp866(unit));
    };
    if (n == 0) return;
    const uint8_t enc = p[0];
    uint32_t i        = 1;
    if (enc == kId3Utf16Bom || enc == kId3Utf16Be) {
        bool big = enc == kId3Utf16Be;
        if (enc == kId3Utf16Bom && i + 2 <= n) {
            big  = p[i] == 0xfeu;
            i   += 2;
        }
        for (; i + 2 <= n; i += 2) {
            const uint16_t u = big ? static_cast<uint16_t>(p[i] << 8 | p[i + 1]) : static_cast<uint16_t>(p[i + 1] << 8 | p[i]);
            if (u == 0) break;
            put(u);
        }
    } else if (enc == kId3Utf8) {
        while (i < n && p[i] != 0) {
            const uint8_t c = p[i];
            if (c < 0x80u) {
                put(c);
                i += 1;
            } else if ((c & 0xe0u) == 0xc0u && i + 2 <= n) {
                put(static_cast<uint16_t>((c & 0x1fu) << 6 | (p[i + 1] & 0x3fu)));
                i += 2;
            } else {
                put('?');
                i += (c & 0xf0u) == 0xe0u ? 3u : (c & 0xf8u) == 0xf0u ? 4u : 1u;
            }
        }
    } else {
        for (; i < n && p[i] != 0; ++i) {
            put(from_cp1251(p[i]));
        }
    }
    while (o > 0 && out[o - 1] == ' ') {
        --o;
    }
    out[o] = '\0';
}

// Место тега по имени кадра: название, исполнитель, альбом, год; kTagNone - не нужен.
int tag_slot(const uint8_t* id, bool v22) {
    static constexpr char kV22[][4] = {"TT2", "TP1", "TAL", "", "TYE"};
    static constexpr char kV23[][5] = {"TIT2", "TPE1", "TALB", "", "TYER"};
    for (int s = 0; s < static_cast<int>(kTags); ++s) {
        if (v22 ? kV22[s][0] != 0 && std::memcmp(id, kV22[s], 3) == 0 : kV23[s][0] != 0 && std::memcmp(id, kV23[s], 4) == 0) return s;
    }
    return !v22 && std::memcmp(id, "TDRC", 4) == 0 ? kTagYear : kTagNone;
}

// Теги из ID3v2.2, 2.3 и 2.4. Тег с рассинхронизацией целиком, сжатые и
// шифрованные кадры пропускаются.
void read_id3(ByteSource src, const uint8_t* head, uint32_t tag_bytes, Track& t) {
    const uint8_t version = head[3];
    const uint8_t flags   = head[5];
    if (version < 2 || version > 4 || (flags & kId3Unsync) != 0) return;
    const bool v22     = version == 2;
    const uint32_t hdr = v22 ? 6u : 10u;
    const uint32_t end = tag_bytes - ((flags & kId3Footer) != 0 ? 10u : 0u);
    uint32_t pos       = 10;
    uint8_t buf[kTextRead];
    if (!v22 && (flags & kId3ExtHeader) != 0) {
        if (!read_at(src, pos, buf, 4)) return;
        pos += version == 4 ? syncsafe(buf) : 4u + be32(buf);
    }
    for (uint32_t k = 0; k < kFramesMax && pos + hdr <= end; ++k) {
        if (!read_at(src, pos, buf, hdr) || buf[0] == 0) return;
        const uint32_t size = v22 ? be24(buf + 3) : version == 4 ? syncsafe(buf + 4) : be32(buf + 4);
        if (size == 0 || size > end - pos - hdr) return;
        const int slot = tag_slot(buf, v22);
        uint32_t at    = pos + hdr;
        uint32_t n     = size;
        bool skip      = slot < 0 || t.tags[slot][0] != '\0';
        if (!v22 && !skip) {
            // Флаги формата кадра: 2.4 - длина данных (+4), 2.3 - группа (+1);
            // сжатие, шифрование и рассинхронизация - мимо.
            const uint8_t f     = buf[9];
            const uint32_t pre  = version == 4 ? ((f & 0x01u) != 0 ? 4u : 0u) : ((f & 0x20u) != 0 ? 1u : 0u);
            skip                = (version == 4 ? (f & 0x0eu) : (f & 0xc0u)) != 0 || pre >= n;
            at                 += pre;
            n                  -= pre;
        }
        if (!skip) {
            const uint32_t take = n < kTextRead ? n : kTextRead;
            if (!read_at(src, at, buf, take)) return;
            put_text(buf, take, t.tags[slot]);
        }
        pos += hdr + size;
    }
}

// Первый кадр в начале кольца: заголовок, за которым по его длине идёт
// такой же. Смещение от начала кольца; n - не нашёлся.
uint32_t first_frame(const uint8_t* p, uint32_t n, Header& h) {
    for (uint32_t i = 0; i + 4 <= n; ++i) {
        Header next;
        if (parse_header(p + i, h) && (i + h.bytes + 4 > n || (parse_header(p + i + h.bytes, next) && next.hz == h.hz))) return i;
    }
    return n;
}

bool track_render_add(void* self, int32_t* l, int32_t* r, uint32_t n) {
    return static_cast<Track*>(self)->stream.render_add(l, r, n);
}

uint32_t track_skip(void* self, uint32_t n) {
    return static_cast<Track*>(self)->stream.skip(n);
}

uint32_t track_starved(const void* self) {
    return static_cast<const Track*>(self)->stream.starved();
}

// Слышимых голосов - каналов файла.
uint32_t track_voices(const void* self) {
    return static_cast<const Track*>(self)->stream.channels();
}

// Средний битрейт по байтам звука и длине в кадрах выхода.
uint32_t kbps_of(uint32_t audio_bytes, uint32_t frames) {
    return static_cast<uint32_t>(uint64_t{audio_bytes} * 8u * kRate / (uint64_t{frames} * 1000u));
}

void track_log_end(const void* self, const soundsinth::audio::StreamEnd& e) {
    const Stream& s = static_cast<const Track*>(self)->stream;
    debug_logf("mp3: played %" PRIu32 " frames%s, render %" PRIu32 "%% of the core, underruns +%" PRIu32 ", starved %" PRIu32 " frames, decoded %" PRIu32
               " MP3 frames\n",
               e.frames, e.ended ? ", the file ended" : "", e.core_pct, e.underruns, s.starved(), s.frames_decoded());
}

} // namespace

bool feed(Track& t, ByteSource src) {
    uint32_t at      = 0;
    uint8_t* dst     = nullptr;
    const uint32_t n = t.stream.feed_room(kFeedBytes, at, dst);
    if (n == 0 || !read_at(src, at, dst, n)) return false;
    t.stream.feed_commit(n);
    return true;
}

bool feed_paced(Track& t, ByteSource src, uint32_t now_us) {
    if (t.stream.buffered() >= kPaceBytes && static_cast<int32_t>(now_us - t.next_feed_us) < 0) return false;
    if (!feed(t, src)) return false;
    t.next_feed_us = now_us + t.feed_us;
    return true;
}

SOUNDSINTH_COLD Track* load_track(ByteSource src, memory::TrackMemory& mem, const char** error) {
    auto fail = [error](const char* why) -> Track* {
        *error = why;
        return nullptr;
    };
    memory::track_memory_reset_for_new_track(mem);
    const uint32_t len = src.size(src.self);
    uint8_t head[10]   = {};
    if (len < sizeof(head) || !read_at(src, 0, head, sizeof(head))) return fail("the file is shorter than an MP3 header");
    const uint32_t tag = id3_bytes(head);
    if (tag >= len) return fail("the ID3 tag is longer than the file");

    Track* const t      = memory::arena_new<Track>(mem.resident);
    void* const work    = memory::arena_alloc(mem.resident, Stream::work_bytes(), 8);
    uint8_t* const ring = memory::psram_resident_new<uint8_t>(mem.psram, kRingBytes);
    if (t == nullptr || work == nullptr) return fail("no arena for the MP3 decoder");
    if (ring == nullptr) return fail("no PSRAM for the MP3 ring");
    memory::psram_freeze_track_data(mem.psram);
    if (tag != 0) read_id3(src, head, tag, *t);

    t->audio_start = tag;
    t->stream.open(ring, work, tag, len);
    while (t->stream.buffered() < kPrefillBytes && !t->stream.feed_done()) {
        if (!feed(*t, src)) return fail("the MP3 file was not read");
    }
    const uint32_t have = t->stream.buffered();
    const uint32_t at   = first_frame(ring, have, t->first);
    if (at == have) return fail("no MP3 frame at the start of the file");
    t->total_frames = frames_from_header(ring + at, have - at, t->first, len - tag - at);
    t->kbps         = t->total_frames != 0 ? kbps_of(len - tag - at, t->total_frames) : t->first.kbps;
    // Кусок за время его звучания / 1.25: kFeedBytes * длина / (1.25 * байт звука).
    t->feed_us = static_cast<uint32_t>(uint64_t{kFeedBytes} * t->total_frames * kFeedUsPerSecond / (uint64_t{len - tag} * kRate));

    t->iface.self       = t;
    t->iface.render_add = &track_render_add;
    t->iface.skip       = &track_skip;
    t->iface.heard      = &track_voices;
    t->iface.starved    = &track_starved;
    t->iface.log_end    = &track_log_end;
    return t;
}

} // namespace soundsinth::mp3
