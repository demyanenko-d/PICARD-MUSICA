// SPDX-License-Identifier: MIT
// Модули трекеров AdLib: регистры OPL после тика, петля, скорость, журнал.
// Сверка состояния регистров с записями AdPlug - стендом, не здесь.

#include "testing.h"

#include <cstring>
#include <memory>
#include <vector>

#include "core/chiptune/a2m.h"
#include "core/chiptune/a2m_unpack.h"
#include "core/chiptune/cff_unpack.h"
#include "core/chiptune/opl_grid.h"
#include "core/chiptune/opl_log.h"
#include "core/chiptune/opl_track.h"
#include "core/chiptune/rad.h"
#include "core/io/memory_byte_source.h"
#include "core/vgm/vgm_track.h"

namespace {

using soundsinth::chiptune::OplLog;
using Bytes = std::vector<uint8_t>;

void text(Bytes& b, const char* s) {
    b.insert(b.end(), s, s + std::strlen(s));
}

// Проигрыватель и его журнал.
template <class P>
struct Play {
    explicit Play(P& player) : p(player), out(1u << 16) {
        w.out = out.data();
        w.cap = static_cast<uint32_t>(out.size());
        log.start(w, p.chip());
        p.start(log);
    }
    void ticks(uint32_t n) {
        while (n-- != 0) {
            p.tick();
            log.tick(p.period());
        }
    }
    P& p;
    Bytes out;
    soundsinth::chiptune::detail::Writer w;
    OplLog log;
};

// Нота, погашенная и взятая в одном тике, - через отсчёт из этого же тика.
void test_opl_log() {
    Bytes out(64);
    soundsinth::chiptune::detail::Writer w;
    w.out = out.data();
    w.cap = static_cast<uint32_t>(out.size());
    OplLog log;
    log.start(w, OplLog::Chip::Opl2);
    log.put(0xb0, 0x20);
    log.put(0xb0, 0x20);
    log.put(0x1b0, 0x20); // у OPL2 второго банка нет
    log.tick(100u << 16);
    CHECK_EQ(w.at, 6u);
    log.put(0xb0, 0x00);
    log.put(0xb0, 0x20);
    log.tick(100u << 16);
    CHECK_EQ(log.samples(), 200u);
    const uint8_t want[] = {0x5a, 0xb0, 0x20, 0x61, 100, 0, 0x5a, 0xb0, 0x00};
    CHECK(std::memcmp(out.data(), want, sizeof(want)) == 0);
}

Bytes rad_song() {
    Bytes b;
    text(b, "RAD by REALiTY!!");
    b.insert(b.end(), {0x10, 0x83}); // скорость 3, описание
    text(b, "\x01  Song\x02name");
    b.insert(b.end(), {0, 1, 0x21, 0x02, 0x10, 0x08, 0xf1, 0xf2, 0x53, 0x54, 0x06, 0x01, 0x02, 0, 1, 0});
    const uint32_t track = static_cast<uint32_t>(b.size()) + 64u;
    b.push_back(static_cast<uint8_t>(track));
    b.push_back(static_cast<uint8_t>(track >> 8));
    b.resize(track);
    // Строка 0: канал 1, нота 1 октавы 4, инструмент 1; строка 2: слайд вверх на 5.
    b.insert(b.end(), {0x00, 0x81, 0x41, 0x10, 0x82, 0x81, 0x00, 0x01, 0x05});
    return b;
}

void test_rad() {
    using soundsinth::chiptune::Rad;
    const Bytes b       = rad_song();
    const uint32_t size = static_cast<uint32_t>(b.size());
    CHECK(soundsinth::chiptune::opl_sniff(b.data(), size, size));
    Rad r;
    CHECK(r.open(b.data(), size));
    CHECK(std::strcmp(r.title(), "Song name") == 0);
    CHECK_EQ(r.period(), 882u << 16);
    Play p(r);
    p.ticks(1);
    CHECK_EQ(p.log.get(0x24), 0x21u); // несущая второго канала
    CHECK_EQ(p.log.get(0x21), 0x02u);
    CHECK_EQ(p.log.get(0x44), 0x10u);
    CHECK_EQ(p.log.get(0xc1) & 15u, 0x06u);
    CHECK_EQ(p.log.get(0xa1), 0x6bu);
    CHECK_EQ(p.log.get(0xb1), 0x31u);
    p.ticks(6);
    CHECK_EQ(p.log.get(0xa1), 0x70u);
    p.ticks(63 * 3 + 1 - 7);
    CHECK_EQ(r.loops(), 1u);
    CHECK(!r.open(b.data(), 30));
}

// Журнал дописывается по ходу игры: звук и длина - как у журнала целиком.
void test_convert_during_play() {
    using namespace soundsinth;
    const Bytes b = rad_song();
    auto whole = std::make_unique<memory::TrackMemory>(), live = std::make_unique<memory::TrackMemory>();
    memory::track_memory_create(*whole);
    memory::track_memory_create(*live);
    io::MemoryByteSource src(b.data(), static_cast<uint32_t>(b.size()));
    chiptune::Track a, t;
    const char* error = nullptr;
    CHECK(chiptune::load_track(src.as_byte_source(), *whole, 0, false, a, &error));
    CHECK(chiptune::load_track_start(src.as_byte_source(), *live, 0, false, t, &error));
    CHECK(a.conversion == nullptr && t.conversion != nullptr);
    CHECK_EQ(vgm::track_frames(*t.player), 0u);
    constexpr uint32_t kBlock = 512;
    uint32_t bad              = 0;
    chiptune::Conversion* c   = t.conversion;
    for (uint32_t at = 0; at < vgm::track_frames(*a.player); at += kBlock) {
        int32_t l[2][kBlock] = {}, r[2][kBlock] = {};
        if (c != nullptr && !chiptune::convert_step(*c)) c = nullptr;
        a.player->render_add(l[0], r[0], kBlock);
        t.player->render_add(l[1], r[1], kBlock);
        bad += std::memcmp(l[0], l[1], sizeof(l[0])) != 0 || std::memcmp(r[0], r[1], sizeof(r[0])) != 0 ? 1u : 0u;
    }
    CHECK_EQ(bad, 0u);
    CHECK(c == nullptr);
    CHECK_EQ(t.player->starved(), 0u);
    CHECK_EQ(t.conversion->track.frames, a.frames);
    CHECK_EQ(vgm::track_frames(*t.player), vgm::track_frames(*a.player));
    char title[16] = {};
    CHECK(t.player->tag(vgm::fmt::kGd3Title, title, sizeof(title)) && std::strcmp(title, "Song name") == 0);
    memory::track_memory_destroy(*whole);
    memory::track_memory_destroy(*live);
}

// Риффы двух инструментов запускают друг друга, в строке сто нот: тик конечен.
void test_rad_riff_storm() {
    using soundsinth::chiptune::Rad;
    constexpr uint32_t kNotes = 100;
    Bytes b;
    text(b, "RAD by REALiTY!!");
    b.insert(b.end(), {0x21, 0x01, 0x00});
    for (const uint8_t inst : {uint8_t{1}, uint8_t{2}}) {
        b.insert(b.end(), {inst, 0, 0x80, 0, 1, 0x40});
        b.insert(b.end(), 20, 0x20);
        b.push_back(static_cast<uint8_t>(1 + 2 * kNotes));
        b.push_back(static_cast<uint8_t>((1 + 2 * kNotes) >> 8));
        b.push_back(0x80);
        for (uint32_t i = 0; i < kNotes; ++i) {
            b.push_back(i + 1 == kNotes ? 0xa1 : 0x21);
            b.push_back(static_cast<uint8_t>(3 - inst));
        }
    }
    b.insert(b.end(), {0, 1, 0, 0, 3, 0, 0x80, 0xa0, 0x01, 0xff, 0xff});
    Rad r;
    CHECK(r.open(b.data(), static_cast<uint32_t>(b.size())));
    Play p(r);
    p.ticks(64);
}

// Surprise! Adlib Tracker 2: дорожка на канале 2, громкость, конец с петлёй.
void test_sa2() {
    using soundsinth::chiptune::OplGrid;
    Bytes b;
    text(b, "SAdT");
    b.push_back(9);
    const size_t inst = b.size();
    b.resize(inst + 31 * 15);
    const uint8_t regs[] = {0x07, 0x21, 0x22, 0xf1, 0xf2, 0x51, 0x52, 0x01, 0x02, 0x4a, 0x85};
    std::memcpy(&b[inst], regs, sizeof(regs));
    const size_t names = b.size();
    b.resize(names + 29 * 17);
    std::memcpy(&b[names + 1], "\"Two", 4);
    std::memcpy(&b[names + 18], "lines\"", 6);
    b.resize(b.size() + 3 + 128);            // список позиций: паттерн 0
    b.insert(b.end(), {1, 0, 1, 0, 125, 0}); // паттернов, длина, петля, темп
    b.resize(b.size() + 512);                // особого арпеджио нет
    const size_t tracks = b.size();
    b.resize(tracks + 64 * 9);
    b[tracks + 1] = 1;
    b.insert(b.end(), {0x80, 0xff});                         // звучат все девять каналов
    b.insert(b.end(), {49 << 1, 0x10, 0x00, 0, 0x0c, 0x14}); // до октавы 4; громкость 20
    b.resize(b.size() + 62 * 3);

    const uint32_t size = static_cast<uint32_t>(b.size());
    std::vector<Bytes> room;
    const OplGrid::Room take{[](void* self, uint32_t bytes) -> void* {
                                 auto& all = *static_cast<std::vector<Bytes>*>(self);
                                 all.emplace_back(bytes);
                                 return all.back().data();
                             },
                             &room};
    OplGrid g;
    CHECK(OplGrid::sniff(b.data(), size));
    CHECK(g.open(b.data(), size, take) == nullptr);
    CHECK(std::strcmp(g.title(), "Two lines") == 0);
    Play p(g);
    CHECK_EQ(g.period(), 882u << 16);
    p.ticks(1);
    CHECK_EQ(p.log.get(0x21), 0x21u);
    CHECK_EQ(p.log.get(0x24), 0x22u);
    CHECK_EQ(p.log.get(0x41), 0x4au);
    CHECK_EQ(p.log.get(0xc1), 0x07u);
    CHECK_EQ(p.log.get(0xa1), 340u & 0xffu);
    CHECK_EQ(p.log.get(0xb1), 0x31u);
    p.ticks(6);
    CHECK_EQ(p.log.get(0x41), 0x40u | (63u - 20u));
    CHECK_EQ(p.log.get(0x44), 0x80u | (63u - 20u));
    p.ticks(63 * 6 - 6);
    CHECK_EQ(g.loops(), 1u);
    CHECK(g.open(b.data(), 700, take) != nullptr);
}

// Строка из словаря и строка, которой в нём ещё нет.
void test_cff_unpack() {
    using namespace soundsinth::chiptune;
    Bytes in;
    text(in, "YsComp\x07"
             "CUD1997\x1a\x04");
    uint32_t bits = 0, have = 0;
    for (const uint32_t code : {4u + 'A', 4u + 'B', 0x104u, 0x106u, 0u}) {
        bits |= code << have;
        for (have += 9; have >= 8; have -= 8, bits >>= 8) {
            in.push_back(static_cast<uint8_t>(bits));
        }
    }
    in.push_back(static_cast<uint8_t>(bits));
    Bytes out(kCffPlainMax);
    std::vector<uint32_t> dictionary(kCffDictionary);
    CHECK_EQ(cff_unpack(in.data(), static_cast<uint32_t>(in.size()), out.data(), dictionary.data()), 7u);
    CHECK(std::memcmp(out.data(), "ABABABA", 7) == 0);
}

// Adlib Tracker II: дорожка 2 на канале 0, громкость, переход со строки.
void test_a2m() {
    using soundsinth::chiptune::A2m;
    constexpr uint32_t kSong = 11717, kPatterns = 8 * 18 * 64 * 4, kInstrumentAt = 8336, kOrderAt = 11586;
    Bytes b;
    text(b, "_A2module_");
    b.insert(b.end(), {0, 0, 0, 0, 8, 1, kSong & 0xffu, kSong >> 8, kPatterns & 0xffu, kPatterns >> 8});
    b.resize(b.size() + 14);
    const size_t song = b.size(), cells = song + kSong + 64 * 4;
    b.resize(song + kSong + kPatterns);
    std::memcpy(&b[song], "\x03Two", 4);
    const uint8_t regs[] = {0x21, 0x22, 0x4a, 0x85, 0xf1, 0xf2, 0x51, 0x52, 0x01, 0x02, 0x06, 0x01};
    std::memcpy(&b[song + kInstrumentAt], regs, sizeof(regs));
    b[song + kOrderAt + 1]   = 0x80; // после паттерна 0 - сначала
    b[song + kOrderAt + 128] = 50;
    b[song + kOrderAt + 129] = 2;
    b[cells]                 = 49;
    b[cells + 1]             = 1;
    b[cells + 4 + 2]         = 12;
    b[cells + 4 + 3]         = 20;
    b[cells + 8 + 2]         = 13;

    std::vector<Bytes> room;
    const A2m::Room take{[](void* self, uint32_t bytes) -> void* {
                             auto& all = *static_cast<std::vector<Bytes>*>(self);
                             all.emplace_back(bytes);
                             return all.back().data();
                         },
                         &room};
    A2m m;
    const uint32_t size = static_cast<uint32_t>(b.size());
    CHECK(A2m::sniff(b.data(), size));
    CHECK(m.open(b.data(), size, take) == nullptr);
    CHECK(std::strcmp(m.title(), "Two") == 0);
    Play p(m);
    CHECK_EQ(m.period(), 882u << 16);
    p.ticks(2);
    CHECK_EQ(p.log.get(0x20), 0x21u);
    CHECK_EQ(p.log.get(0x43), 0x85u);
    CHECK_EQ(p.log.get(0xc0), 0x16u);
    CHECK_EQ(p.log.get(0xa0), 0x57u);
    CHECK_EQ(p.log.get(0xb0), 0x31u);
    p.ticks(2);
    CHECK_EQ(p.log.get(0x43), 0x80u | (63u - 20u));
    CHECK_EQ(m.loops(), 0u);
    p.ticks(2);
    CHECK_EQ(m.loops(), 1u);
    CHECK(m.open(b.data(), size / 2, take) != nullptr);
}

// ABABABA и ABA потоками LZW, LZSS и aPLib.
void test_a2m_unpack() {
    using namespace soundsinth::chiptune;
    std::vector<uint32_t> work(kA2mUnpackWords);
    char out[16] = {};
    auto check   = [&](uint32_t version, const Bytes& in, const char* plain) {
        const uint32_t n = static_cast<uint32_t>(std::strlen(plain));
        CHECK_EQ(a2m_unpack(version, in.data(), static_cast<uint32_t>(in.size()), reinterpret_cast<uint8_t*>(out), sizeof(out), work.data()), n);
        CHECK(std::memcmp(out, plain, n) == 0);
    };
    Bytes lzw;
    uint32_t bits = 0, have = 0;
    for (const uint32_t code : {0x100u, uint32_t{'A'}, uint32_t{'B'}, 0x102u, 0x104u, 0x101u}) {
        bits |= code << have;
        for (have += 9; have >= 8; have -= 8, bits >>= 8) {
            lzw.push_back(static_cast<uint8_t>(bits));
        }
    }
    lzw.push_back(static_cast<uint8_t>(bits));
    check(2, lzw, "ABABABA");
    check(3, {0x03, 'A', 'B', 0xee, 0xf2}, "ABABABA");
    check(9, {'A', 0x72, 'B', 0xc0, 0x00}, "ABA");
}

} // namespace

void run_opl_track_tests() {
    test_opl_log();
    test_rad();
    test_convert_during_play();
    test_rad_riff_storm();
    test_sa2();
    test_cff_unpack();
    test_a2m();
    test_a2m_unpack();
}
