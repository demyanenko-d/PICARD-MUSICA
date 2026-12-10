// SPDX-License-Identifier: MIT
// Поток MP3: заголовок кадра, тег ID3v2 в CP866, длина по битрейту и по
// заголовку Xing, кольцо с нехваткой данных, перемотка по заголовкам и
// конец файла. Кадры - тишина MPEG-1 Layer III: побочная информация из нулей
// декодируется в нули, звук сверяется отдельно с самим minimp3.

#include "testing.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <vector>

#include "core/io/memory_byte_source.h"
#include "core/memory/track_memory.h"
#include "core/mp3/mp3_track.h"

namespace {

using soundsinth::mp3::Header;
using soundsinth::mp3::Track;

// MPEG-1 Layer III, 128 кбит/с, 44100 Гц, без CRC и заполнения, стерео.
constexpr uint8_t kHead[4]   = {0xff, 0xfb, 0x90, 0x00};
constexpr uint32_t kFrame    = 417;
constexpr uint32_t kPerFrame = 1152;

using Bytes = std::vector<uint8_t>;

void frames(Bytes& b, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        b.insert(b.end(), kHead, kHead + 4);
        b.insert(b.end(), kFrame - 4, 0);
    }
}

void be32(Bytes& b, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) {
        b.push_back(static_cast<uint8_t>(v >> s));
    }
}

// Кадр ID3v2.3: имя, длина, флаги, данные.
void id3_frame(Bytes& b, const char* id, std::initializer_list<uint8_t> data) {
    b.insert(b.end(), id, id + 4);
    be32(b, static_cast<uint32_t>(data.size()));
    b.push_back(0);
    b.push_back(0);
    b.insert(b.end(), data);
}

// Тег ID3v2.3: картинка впереди (её плата пропускает), название в CP1251,
// исполнитель в UTF-16 с меткой порядка, альбом в UTF-8, год; хвост нулями.
Bytes id3_tag() {
    Bytes body;
    body.insert(body.end(), {'A', 'P', 'I', 'C'});
    be32(body, 5000);
    body.insert(body.end(), 5002, 0);
    id3_frame(body, "TIT2", {0, 0xcf, 0xf0, 0xe8, 0xe2, 0xe5, 0xf2, ' '});
    id3_frame(body, "TPE1", {1, 0xff, 0xfe, 'A', 0, 'b', 0, 0, 0});
    id3_frame(body, "TALB", {3, 0xd0, 0x81, '1'});
    id3_frame(body, "TYER", {0, '1', '9', '9', '9'});
    body.insert(body.end(), 100, 0);
    const uint32_t n = static_cast<uint32_t>(body.size());
    Bytes tag        = {'I',
                        'D',
                        '3',
                        3,
                        0,
                        0,
                        static_cast<uint8_t>(n >> 21 & 0x7f),
                        static_cast<uint8_t>(n >> 14 & 0x7f),
                        static_cast<uint8_t>(n >> 7 & 0x7f),
                        static_cast<uint8_t>(n & 0x7f)};
    tag.insert(tag.end(), body.begin(), body.end());
    return tag;
}

struct Mem {
    soundsinth::memory::TrackMemory* m = new soundsinth::memory::TrackMemory();
    Mem() { soundsinth::memory::track_memory_create(*m); }
    ~Mem() {
        soundsinth::memory::track_memory_destroy(*m);
        delete m;
    }
};

// Кадров выхода до конца файла или, без пополнения, до нехватки данных; по
// кадру за вызов. feed - пополнять кольцо. Ненулевые отсчёты - в nonzero.
uint32_t play_out(Track& t, soundsinth::io::ByteSource src, bool feed, uint32_t& nonzero) {
    uint32_t out = 0;
    for (uint32_t guard = 0; guard < 1000000u; ++guard) {
        while (feed && soundsinth::mp3::feed(t, src)) {
        }
        int32_t l = 0, r = 0;
        const uint32_t starved = t.stream.starved();
        if (!t.stream.render_add(&l, &r, 1)) return out;
        nonzero += l != 0 || r != 0;
        if (t.stream.starved() != starved) {
            if (!feed) return out;
            continue;
        }
        ++out;
    }
    return out;
}

void test_mp3_header() {
    std::printf("test_mp3_header\n");
    Header h;
    CHECK(soundsinth::mp3::parse_header(kHead, h));
    CHECK(h.mpeg1 && h.hz == 44100 && h.kbps == 128 && h.bytes == kFrame && h.samples == kPerFrame && h.channels == 2 && !h.crc);
    // MPEG-2, 64 кбит/с, 22050 Гц, моно, с заполнением: 72000 * 64 / 22050 + 1.
    const uint8_t mpeg2[4] = {0xff, 0xf3, 0x82, 0xc0};
    CHECK(soundsinth::mp3::parse_header(mpeg2, h));
    CHECK(!h.mpeg1 && h.hz == 22050 && h.kbps == 64 && h.bytes == 209 && h.samples == 576 && h.channels == 1);
    // Layer II, свободный битрейт, запрещённая частота - не кадр Layer III.
    for (const uint8_t b1 : {uint8_t{0xfd}, uint8_t{0xfb}}) {
        const uint8_t bad[4] = {0xff, b1, static_cast<uint8_t>(b1 == 0xfd ? 0x90 : 0x0c), 0};
        CHECK(!soundsinth::mp3::parse_header(bad, h));
    }
    const Bytes tag = id3_tag();
    CHECK(soundsinth::mp3::sniff(kHead, 4) && soundsinth::mp3::sniff(tag.data(), 4));
    CHECK(!soundsinth::mp3::sniff(reinterpret_cast<const uint8_t*>("MThd"), 4) && !soundsinth::mp3::sniff(reinterpret_cast<const uint8_t*>("IMPM"), 4));
    CHECK_EQ(soundsinth::mp3::id3_bytes(tag.data()), static_cast<uint32_t>(tag.size()));
    CHECK_EQ(soundsinth::mp3::id3_bytes(kHead), 0u);
}

// Тег и длина по битрейту; файл играет до конца отсчёт в отсчёт.
void test_mp3_tags_and_end() {
    std::printf("test_mp3_tags_and_end\n");
    Bytes file               = id3_tag();
    const uint32_t tag_bytes = static_cast<uint32_t>(file.size());
    frames(file, 40);
    Mem mem;
    soundsinth::io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
    const char* error = nullptr;
    Track* const t    = soundsinth::mp3::load_track(src.as_byte_source(), *mem.m, &error);
    CHECK(t != nullptr);
    if (t == nullptr) return;
    CHECK_EQ(t->audio_start, tag_bytes);
    CHECK(std::strcmp(t->tags[0], "\x8f\xe0\xa8\xa2\xa5\xe2") == 0); // Привет в CP866, пробел в конце отброшен
    CHECK(std::strcmp(t->tags[1], "Ab") == 0);
    CHECK(std::strcmp(t->tags[2], "\xf0"
                                  "1") == 0);
    CHECK(t->tags[3][0] == '\0' && std::strcmp(t->tags[4], "1999") == 0);
    CHECK_EQ(t->total_frames, static_cast<uint32_t>(40ull * kFrame * 8u * 44100u / 128000u));
    // Буферы декодера - в арене, кольцо - в PSRAM трека.
    CHECK(reinterpret_cast<uint8_t*>(t) >= mem.m->resident.base && reinterpret_cast<uint8_t*>(t) < mem.m->resident.base + mem.m->resident.capacity);
    uint32_t nonzero = 0;
    CHECK_EQ(play_out(*t, src.as_byte_source(), true, nonzero), 40u * kPerFrame);
    CHECK_EQ(nonzero, 0u);
    CHECK_EQ(t->stream.frames_decoded(), 40u);
    CHECK_EQ(t->stream.starved(), 0u);
    // Конец держится: дальше источник ничего не прибавляет.
    int32_t l[4] = {}, r[4] = {};
    CHECK(!t->stream.render_add(l, r, 4));
}

// Кольцо наполнено только до старта: декодер доходит до его края и молчит,
// после пополнения продолжает с того же места.
void test_mp3_starve() {
    std::printf("test_mp3_starve\n");
    Bytes file;
    frames(file, 300);
    Mem mem;
    soundsinth::io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
    const char* error = nullptr;
    Track* const t    = soundsinth::mp3::load_track(src.as_byte_source(), *mem.m, &error);
    CHECK(t != nullptr);
    if (t == nullptr) return;
    CHECK(t->stream.buffered() >= soundsinth::mp3::kPrefillBytes && t->stream.buffered() < file.size());
    uint32_t nonzero    = 0;
    const uint32_t head = play_out(*t, src.as_byte_source(), false, nonzero);
    CHECK(t->stream.starved() > 0);
    CHECK(t->stream.frames_decoded() < 300u && head < 300u * kPerFrame);
    const uint32_t tail = play_out(*t, src.as_byte_source(), true, nonzero);
    CHECK_EQ(head + tail, 300u * kPerFrame);
    CHECK_EQ(t->stream.frames_decoded(), 300u);
}

// Перемотка идёт по заголовкам кадров, без декодирования, и не дальше
// того, что уже в кольце.
void test_mp3_skip() {
    std::printf("test_mp3_skip\n");
    Bytes file;
    frames(file, 300);
    Mem mem;
    soundsinth::io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
    const char* error = nullptr;
    Track* const t    = soundsinth::mp3::load_track(src.as_byte_source(), *mem.m, &error);
    CHECK(t != nullptr);
    if (t == nullptr) return;
    CHECK_EQ(t->stream.skip(10u * kPerFrame), 10u * kPerFrame);
    CHECK_EQ(t->stream.frames_decoded(), 0u);
    // Дальше кольца: в нём меньше 300 кадров, перемотка встаёт у края.
    const uint32_t far = t->stream.skip(1000u * kPerFrame);
    CHECK(far > 0 && far < 290u * kPerFrame);
    uint32_t nonzero    = 0;
    const uint32_t rest = play_out(*t, src.as_byte_source(), true, nonzero);
    CHECK_EQ(10u * kPerFrame + far + rest, 300u * kPerFrame);
}

// Ниже kPaceBytes кольцо пополняется без ожидания, выше - кусок не раньше
// feed_us после прошлого: 128 кбит/с - 4096 Б звучат 256 мс, шаг 205 мс.
void test_mp3_pace() {
    std::printf("test_mp3_pace\n");
    Bytes file;
    frames(file, 1000);
    Mem mem;
    soundsinth::io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
    const char* error = nullptr;
    Track* const t    = soundsinth::mp3::load_track(src.as_byte_source(), *mem.m, &error);
    CHECK(t != nullptr);
    if (t == nullptr) return;
    CHECK(t->feed_us > 204000u && t->feed_us < 206000u);
    while (t->stream.buffered() < soundsinth::mp3::kPaceBytes) {
        if (!soundsinth::mp3::feed_paced(*t, src.as_byte_source(), 0)) break;
    }
    CHECK(t->stream.buffered() >= soundsinth::mp3::kPaceBytes);
    CHECK(!soundsinth::mp3::feed_paced(*t, src.as_byte_source(), 0));
    CHECK(!soundsinth::mp3::feed_paced(*t, src.as_byte_source(), t->feed_us - 1u));
    CHECK(soundsinth::mp3::feed_paced(*t, src.as_byte_source(), t->feed_us));
    CHECK(!soundsinth::mp3::feed_paced(*t, src.as_byte_source(), t->feed_us));
}

// Длина из заголовка Xing; не MP3 за тегом - отказ с причиной.
void test_mp3_xing_and_reject() {
    std::printf("test_mp3_xing_and_reject\n");
    Bytes file;
    frames(file, 40);
    std::memcpy(file.data() + 36, "Xing", 4);
    file[36 + 7]  = 1;  // флаги: есть число кадров
    file[36 + 11] = 39; // кадров без самого Xing
    Mem mem;
    {
        soundsinth::io::MemoryByteSource src(file.data(), static_cast<uint32_t>(file.size()));
        const char* error = nullptr;
        Track* const t    = soundsinth::mp3::load_track(src.as_byte_source(), *mem.m, &error);
        CHECK(t != nullptr && t->total_frames == 39u * kPerFrame);
    }
    Bytes junk = id3_tag();
    junk.insert(junk.end(), 20000, 0x55);
    soundsinth::io::MemoryByteSource src(junk.data(), static_cast<uint32_t>(junk.size()));
    const char* error = nullptr;
    CHECK(soundsinth::mp3::load_track(src.as_byte_source(), *mem.m, &error) == nullptr && error != nullptr);
}

} // namespace

void run_mp3_tests() {
    test_mp3_header();
    test_mp3_tags_and_end();
    test_mp3_starve();
    test_mp3_skip();
    test_mp3_pace();
    test_mp3_xing_and_reject();
}
