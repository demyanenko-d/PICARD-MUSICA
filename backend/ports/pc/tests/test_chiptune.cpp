// SPDX-License-Identifier: MIT
// Модуль PT3 из одной строки: регистры первого кадра (период по таблице
// PT 3.4, громкость, микшер, огибающая и её перезапуск в R13), петля по
// скорости строки, опознание пары 02TS и пары двумя файлами, перевод модуля в журнал VGM:
// число чипов, раскладка, длина с повтором петли и затуханием. Покадровая
// сверка с ZXTune на корпусе - стендом, не здесь.

#include "testing.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <utility>
#include <vector>

#include "core/io/memory_byte_source.h"
#include "core/memory/track_memory.h"
#include "core/chiptune/asc.h"
#include "core/chiptune/chiptune_track.h"
#include "core/chiptune/etracker.h"
#include "core/chiptune/pt2.h"
#include "core/chiptune/pt3.h"
#include "core/chiptune/sqt.h"
#include "core/chiptune/stc.h"
#include "core/chiptune/pt1.h"
#include "core/chiptune/gtr.h"
#include "core/chiptune/psm.h"
#include "core/chiptune/ftc.h"
#include "core/chiptune/psc.h"
#include "core/chiptune/dump.h"
#include "core/chiptune/ayemul.h"
#include "core/chiptune/kss.h"
#include "core/chiptune/nsf.h"
#include "core/chiptune/s98.h"
#include "core/chiptune/sap.h"
#include "core/chiptune/sndh.h"
#include "core/chiptune/tfe.h"
#include "core/chiptune/stp.h"
#include "core/chiptune/tfm.h"
#include "core/chiptune/unpack.h"
#include "core/chiptune/ice.h"
#include "core/chiptune/ym_fx.h"
#include "core/vgm/vgm_track.h"

namespace {

using Bytes = std::vector<uint8_t>;

void put16(Bytes& b, uint32_t at, uint32_t v) {
    b[at]     = static_cast<uint8_t>(v);
    b[at + 1] = static_cast<uint8_t>(v >> 8);
}

// Одна позиция, паттерн в строку, скорость 3. Канал A - нота C-5, канал B -
// та же нота с огибающей 1 периода 0x10, канал C пуст.
Bytes module() {
    Bytes b(203, 0);
    std::memcpy(b.data(), "ProTracker 3.6 compilation of TEST", 34);
    for (uint32_t i = 34; i < 62; ++i)
        b[i] = ' ';
    std::memcpy(b.data() + 62, " by ME", 6);
    for (uint32_t i = 68; i < 98; ++i)
        b[i] = ' ';
    b[98]  = 0x20; // один чип
    b[100] = 3;    // скорость
    b[201] = 0;    // позиция: паттерн 0
    b[202] = 0xff;
    put16(b, 103, 203);
    const uint32_t pat = 203, a = pat + 6, bb = a + 3, c = bb + 5, smp = c + 1, orn = smp + 6;
    b.resize(orn + 3, 0);
    put16(b, pat, a);
    put16(b, pat + 2, bb);
    put16(b, pat + 4, c);
    const uint8_t chan_a[] = {0xd1, 0x80, 0x00};
    const uint8_t chan_b[] = {0xb2, 0x00, 0x10, 0xd1, 0x80};
    std::memcpy(b.data() + a, chan_a, sizeof(chan_a));
    std::memcpy(b.data() + bb, chan_b, sizeof(chan_b));
    b[c] = 0xd0;
    // Сэмпл 1: строка - уровень 15, тон есть, шума нет, огибающая разрешена.
    const uint8_t sample[] = {0, 1, 0x00, 0x8f, 0x00, 0x00};
    std::memcpy(b.data() + smp, sample, sizeof(sample));
    put16(b, 105 + 2, smp);
    const uint8_t ornament[] = {0, 1, 0};
    std::memcpy(b.data() + orn, ornament, sizeof(ornament));
    put16(b, 169, orn);
    return b;
}

Bytes pair(const Bytes& m) {
    Bytes b = m;
    b.insert(b.end(), m.begin(), m.end());
    const uint32_t n       = static_cast<uint32_t>(m.size());
    const uint8_t tail[16] = {'P', 'T', '3', '!', static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8),
                              'P', 'T', '3', '!', static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8),
                              '0', '2', 'T', 'S'};
    b.insert(b.end(), tail, tail + 16);
    return b;
}

// Пара двумя файлами TR-DOS: первый модуль до конца сектора, второй за ним,
// без подвала. title - название второго.
Bytes split(const Bytes& m, const char* title) {
    Bytes b = m, s = m;
    b.resize((m.size() + 255) / 256 * 256, 0);
    std::memcpy(s.data() + 30, title, 4);
    b.insert(b.end(), s.begin(), s.end());
    return b;
}

void test_frames() {
    const Bytes m = module();
    CHECK(soundsinth::chiptune::Pt3::sniff(m.data(), static_cast<uint32_t>(m.size())));
    static soundsinth::chiptune::Pt3 p;
    CHECK(p.open(m.data(), static_cast<uint32_t>(m.size())));
    CHECK_EQ(p.chips(), 1u);
    char text[40];
    p.text(false, text, sizeof(text));
    CHECK(std::strcmp(text, "TEST") == 0);
    p.text(true, text, sizeof(text));
    CHECK(std::strcmp(text, "ME") == 0);

    soundsinth::chiptune::ChipRegs r[2];
    p.frame(r);
    const uint16_t c5 = soundsinth::chiptune::kProTracker34[48];
    CHECK_EQ(r[0].r[0] | r[0].r[1] << 8, static_cast<int>(c5));
    CHECK_EQ(r[0].r[2] | r[0].r[3] << 8, static_cast<int>(c5));
    CHECK_EQ(r[0].r[7], 0x18); // шум A и B выключен, тон включён
    CHECK_EQ(r[0].r[8], 15);
    CHECK_EQ(r[0].r[9], 0x1f); // B под огибающей
    CHECK_EQ(r[0].r[10], 0);   // C молчит
    CHECK(r[0].env && r[0].r[13] == 1);
    CHECK_EQ(r[0].r[11], 0x10);
    // Строка идёт три кадра, R13 пишется только в первом; затем петля.
    p.frame(r);
    CHECK(!r[0].env);
    p.frame(r);
    CHECK_EQ(p.loops(), 1u);
}

// Окно сменного кода: трек отдаёт верх пула до сброса; арена кончается у
// окна; отдать нельзя, когда у вершины уже лежат метаданные или сценарий.
void test_hot_window() {
    using namespace soundsinth::memory;
    alignas(kArenaBaseAlign) uint8_t pool[256];
    Arena a;
    arena_init(a, pool, sizeof(pool));
    CHECK(arena_hold_top(a, 64) && a.capacity == 192 && a.floor == 192);
    CHECK(arena_alloc(a, 192, 1) != nullptr && arena_alloc(a, 1, 1) == nullptr);
    CHECK(arena_hold_top(a, 64)); // повтор в том же треке
    arena_reset(a);
    CHECK(a.capacity == sizeof(pool) && a.held == 0 && a.floor == sizeof(pool));
    CHECK(arena_alloc(a, 200, 1) != nullptr && !arena_hold_top(a, 64));
    arena_reset(a);
    TrackScratch scratch{&a, Scratch::None};
    CHECK(scratch_take(scratch, Scratch::Unpack, 32) != nullptr && !arena_hold_top(a, 64));
    scratch_leave(scratch, Scratch::Unpack);
    CHECK(arena_hold_top(a, 64));
    // Новый пул забывает удержанный верх прежнего.
    arena_init(a, pool, sizeof(pool));
    CHECK(a.held == 0 && a.capacity == sizeof(pool));
    // Огромный размер не переполняет проверку границы.
    CHECK(arena_alloc(a, 16, 1) != nullptr);
    CHECK(arena_alloc(a, ~static_cast<size_t>(0) - 8u, 1) == nullptr && a.offset == 16);
}

// Блок MTC: метка, длина старшим байтом вперёд, данные, выравнивание на 2.
void chunk(Bytes& out, const char* id, const Bytes& d) {
    out.insert(out.end(), id, id + 4);
    for (int k = 3; k >= 0; --k) {
        out.push_back(static_cast<uint8_t>(d.size() >> (8 * k)));
    }
    out.insert(out.end(), d.begin(), d.end());
    if (d.size() % 2 != 0) out.push_back(0);
}

// ICE: поток с конца. Десять букв как есть, их копия, ещё буква. Битый поток
// не выходит за буфер.
void test_ice() {
    std::printf("test_ice\n");
    Bytes order  = {0x80};
    uint32_t bit = 0;
    size_t slot  = 0;
    auto put     = [&](uint32_t v, uint32_t n) {
        for (; n != 0; --n) {
            if (bit == 0) {
                order.push_back(0);
                slot = order.size() - 1;
                bit  = 8;
            }
            --bit;
            order[slot] = static_cast<uint8_t>(order[slot] | ((v >> (n - 1)) & 1u) << bit);
        }
    };
    const char text[] = "0123456789";
    put(1, 1); // есть буквы
    put(1, 1); // не одна
    put(3, 2); // не 2-4
    put(3, 2); // не 5-7
    put(2, 3); // 8 + 2 = 10
    for (int i = 9; i >= 0; --i) {
        order.push_back(static_cast<uint8_t>(text[i]));
    }
    put(15, 4); // длина от 10
    put(0, 10); // ровно 10
    put(2, 2);  // расстояние 5 битами
    put(1, 5);  // 10 + 1 - 1
    put(1, 1);
    put(0, 1); // одна буква
    order.push_back('X');
    Bytes f = {'I', 'C', 'E', '!'};
    for (const uint32_t v : {static_cast<uint32_t>(12 + order.size()), 21u}) {
        for (int k = 3; k >= 0; --k) {
            f.push_back(static_cast<uint8_t>(v >> (8 * k)));
        }
    }
    f.insert(f.end(), order.rbegin(), order.rend());
    const auto n = static_cast<uint32_t>(f.size());
    CHECK_EQ(soundsinth::chiptune::ice_unpacked(f.data(), n), 21u);
    Bytes out(64, 0xa5);
    CHECK(soundsinth::chiptune::ice_unpack(f.data(), n, out.data()));
    CHECK(std::memcmp(out.data(), "X01234567890123456789", 21) == 0 && out[21] == 0xa5);
    for (uint32_t i = 12; i < n; ++i) {
        for (uint32_t k = 0; k < 8; ++k) {
            Bytes bad  = f;
            bad[i]    ^= static_cast<uint8_t>(1u << k);
            Bytes to(64, 0xa5);
            (void)soundsinth::chiptune::ice_unpack(bad.data(), n, to.data());
            CHECK(to[21] == 0xa5);
        }
    }
    CHECK_EQ(soundsinth::chiptune::ice_unpacked(f.data(), n - 1), 0u);
}

// YM6 с эффектами таймеров: SID на канале A (64 * 60 - 640 Гц) и ударная из
// четырёх отсчётов на канале B. Без эффектов запись играет журналом.
void test_ym_fx() {
    std::printf("test_ym_fx\n");
    using soundsinth::chiptune::YmFx;
    constexpr uint32_t kFrames = 50;
    auto be32                  = [](Bytes& b, uint32_t v) {
        for (int k = 3; k >= 0; --k) {
            b.push_back(static_cast<uint8_t>(v >> (8 * k)));
        }
    };
    auto file = [&](bool sid, bool drum) {
        Bytes b = {'Y', 'M', '6', '!', 'L', 'e', 'O', 'n', 'A', 'r', 'D', '!'};
        be32(b, kFrames);
        be32(b, 0); // строками, отсчёты без знака
        b.insert(b.end(), {0, static_cast<uint8_t>(drum ? 1 : 0)});
        be32(b, 2000000);
        b.insert(b.end(), {0, 50, 0, 0, 0, 0, 0, 0});
        if (drum) {
            be32(b, 4);
            b.insert(b.end(), {0, 255, 40, 0});
        }
        b.insert(b.end(), {'T', 0, 'A', 0, 'C', 0});
        for (uint32_t i = 0; i < kFrames; ++i) {
            uint8_t row[16] = {100, 1, 200, 2, 0, 0, 0, 0x38, 12, 0, 0, 0, 0, 0xff, 0, 0};
            if (sid) {
                row[1]  |= 0x10; // вид 0 - SID, канал A
                row[6]  |= 5u << 5;
                row[14]  = 60;
            }
            if (drum && i == 3) {
                row[3]  |= 0x60; // вид 1 - ударная, канал B
                row[7]  |= 0x12;
                row[8]  |= 1u << 5;
                row[15]  = 100; // 2457600 / 4 / 100 = 6144 Гц
            }
            b.insert(b.end(), row, row + 16);
        }
        b.insert(b.end(), {'E', 'n', 'd', '!'});
        return b;
    };
    struct Write {
        uint32_t frame, sample;
        uint8_t reg, val;
    };
    struct Log {
        std::vector<Write> w;
        uint32_t frame = 0;
    };
    Bytes mem(4096);
    soundsinth::chiptune::Lh5Work work;
    for (const bool drum : {false, true}) {
        const Bytes b = file(true, drum);
        YmFx fx;
        CHECK(fx.open(b.data(), static_cast<uint32_t>(b.size()), mem.data(), static_cast<uint32_t>(mem.size()), work));
        CHECK_EQ(fx.periods(), 2 * kFrames);
        Log log;
        const soundsinth::chiptune::CmdSink sink{&log, [](void* self, uint32_t sample, const uint8_t* p, uint32_t n) {
                                                     auto& l = *static_cast<Log*>(self);
                                                     if (n == 4) l.w.push_back({l.frame, sample, p[1], p[2]});
                                                 }};
        uint32_t samples = 0;
        for (; log.frame < kFrames; ++log.frame) {
            fx.frame(sink);
            samples += fx.period_samples();
        }
        CHECK_EQ(samples, 44100u);
        uint32_t sid = 0;
        std::vector<Write> hit;
        for (const Write& w : log.w) {
            if (w.reg == 8) {
                CHECK_EQ(w.val, sid % 2 == 0 ? 12 : 0);
                ++sid;
            } else {
                hit.push_back(w);
            }
        }
        CHECK(sid >= 640 && sid <= 641);
        CHECK_EQ(hit.size(), drum ? 4u : 0u);
        if (hit.size() == 4) {
            const uint8_t level[4] = {0, 15, 9, 0};
            for (uint32_t i = 0; i < 4; ++i) {
                CHECK(hit[i].frame == 3 && hit[i].reg == 9 && hit[i].val == level[i] && hit[i].sample == i * 44100u / 6144u);
            }
        }
    }
    const Bytes plain = file(false, false);
    YmFx fx;
    CHECK(!fx.open(plain.data(), static_cast<uint32_t>(plain.size()), mem.data(), static_cast<uint32_t>(mem.size()), work));
    // Ударная длиннее файла - отказ, а не чтение за концом.
    Bytes bad = file(true, true);
    bad[34]   = 0x7f;
    CHECK(!fx.open(bad.data(), static_cast<uint32_t>(bad.size()), mem.data(), static_cast<uint32_t>(mem.size()), work));
    // Кадров в заголовке больше, чем в файле.
    Bytes cut = file(true, false);
    cut[12]   = 0xff;
    CHECK(fx.open(cut.data(), static_cast<uint32_t>(cut.size()), mem.data(), static_cast<uint32_t>(mem.size()), work));
    CHECK_EQ(fx.periods(), 2 * kFrames);
}

// Контейнер MTC: одна, две и три партии AY; третья - SSG YM2203. Два DATA в
// одной партии - варианты, звучит первый. Битый и с чужой партией - отказ.
void test_mtc() {
    std::printf("test_mtc\n");
    const Bytes m   = module();
    const Bytes psg = {'P', 'S', 'G', 0x1a, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0x00, 0x10, 0x08, 0x0f, 0x07, 0x3e, 0xff, 0xfd};
    auto box        = [&](std::initializer_list<const Bytes*> parts, bool variants) {
        Bytes tune, file;
        chunk(tune, "NAME", {'T', 'u', 'n', 'e', '1'});
        for (const Bytes* p : parts) {
            Bytes track;
            chunk(track, "DATA", *p);
            if (variants) chunk(track, "DATA", psg);
            chunk(tune, "TRCK", track);
        }
        chunk(file, "MTC1", tune);
        return file;
    };
    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    auto load = [&](const Bytes& f, soundsinth::chiptune::Track& t) {
        soundsinth::io::MemoryByteSource src(f.data(), static_cast<uint32_t>(f.size()));
        const char* error = nullptr;
        return soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error);
    };
    struct Case {
        Bytes file;
        uint32_t chips;
    };
    const Case cases[] = {{box({&m}, true), 1}, {box({&m, &psg}, false), 2}, {box({&m, &psg, &m}, false), 3}};
    for (const Case& c : cases) {
        const auto n = static_cast<uint32_t>(c.file.size());
        CHECK(soundsinth::chiptune::sniff(c.file.data(), n < 512 ? n : 512, n));
        soundsinth::chiptune::Track t;
        CHECK(load(c.file, t));
        if (t.player == nullptr) continue;
        CHECK(std::strcmp(t.format, "MTC") == 0);
        const soundsinth::vgm::Info& info = t.player->info();
        CHECK_EQ(info.count, c.chips);
        uint32_t opn = 0;
        for (uint32_t i = 0; i < info.count; ++i) {
            CHECK_EQ(info.chips[i].layout, 0); // раскладка настройки у всех, и у SSG
            opn += info.chips[i].kind == soundsinth::vgm::Chip::Ym2203 ? 1u : 0u;
        }
        CHECK_EQ(opn, c.chips == 3 ? 1u : 0u);
    }
    soundsinth::chiptune::Track t;
    const Bytes four = box({&m, &m, &m, &m}, false), junk = {'j', 'u', 'n', 'k', 0, 0, 0, 0};
    CHECK(!load(four, t));
    CHECK(!load(box({&m, &junk}, false), t));
    Bytes cut = cases[0].file;
    cut.resize(40);
    CHECK(!load(cut, t));
    delete mem;
}

void test_pair_and_log() {
    const Bytes m = module(), ts = pair(m), halves = split(m, "TEST"), other = split(m, "BEST");
    const uint32_t n = static_cast<uint32_t>(ts.size());
    CHECK(soundsinth::chiptune::sniff(ts.data(), n, n));

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    for (const Bytes* f : {&m, &ts, &halves, &other}) {
        soundsinth::io::MemoryByteSource src(f->data(), static_cast<uint32_t>(f->size()));
        soundsinth::chiptune::Track t;
        const char* error = nullptr;
        CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error));
        if (t.player == nullptr) continue;
        const soundsinth::vgm::Info& info = t.player->info();
        CHECK_EQ(info.count, f == &m || f == &other ? 1u : 2u);
        CHECK_EQ(info.chips[0].layout, 0); // ACB
        CHECK_EQ(t.version, 0x360);
        CHECK(std::strcmp(t.format, "PT3") == 0);
        // Песня 3 кадра, повтор петли 3 кадра, затем затухание.
        const uint32_t fade = soundsinth::vgm::kFadeFrames / 882u;
        CHECK_EQ(t.frames, 6u + fade);
        CHECK_EQ(soundsinth::vgm::track_frames(*t.player), t.frames * 882u);
        char title[16];
        CHECK(t.player->tag(0, title, sizeof(title)) && std::strcmp(title, "TEST") == 0);
    }
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// E-Tracker: одна позиция, паттерн в строку. Канал 0 - сэмпл 0, нота 24
// (октава 2), огибающая 0x96; каналы 1-5 пусты. Сэмпл: префикс 0x06 - пять
// строк следующей строки тона (тон и шум), уровни 05..01, затем конец.
Bytes etracker() {
    Bytes b(0x1e, 0);
    std::memcpy(b.data() + 10, "ETracker (C) BY ESI.", 20);
    auto at              = [&b]() { return static_cast<uint32_t>(b.size()); };
    auto add             = [&b](std::initializer_list<uint8_t> v) { b.insert(b.end(), v.begin(), v.end()); };
    const uint32_t chan0 = at();
    add({0x52, 0x72 + 24, 0x22, 0xd2, 0x51});
    const uint32_t empty = at();
    add({0xd2, 0x51});
    const uint32_t sample = at();
    add({0x06, 0x31, 0x00, 0x05, 0x04, 0x03, 0x02, 0x01, 0xfc});
    const uint32_t samples = at();
    add({static_cast<uint8_t>(sample), static_cast<uint8_t>(sample >> 8)});
    const uint32_t orns = at();
    add({0, 0});
    const uint32_t decode = at();
    add({0xf0, 0x00});
    const uint32_t positions = at();
    add({0x00, 0xff});
    const uint32_t patterns = at();
    for (uint32_t c = 0; c < 6; ++c) {
        const uint32_t o = c == 0 ? chan0 : empty;
        add({static_cast<uint8_t>(o), static_cast<uint8_t>(o >> 8)});
    }
    if (b.size() < 96) b.resize(96, 0); // меньше эталон не принимает
    put16(b, 0, positions);
    put16(b, 2, patterns);
    put16(b, 4, samples);
    put16(b, 6, orns);
    put16(b, 8, decode);
    return b;
}

void test_etracker() {
    const Bytes m    = etracker();
    const uint32_t n = static_cast<uint32_t>(m.size());
    CHECK_EQ(soundsinth::chiptune::ETracker::sniff(m.data(), n, n), 0);
    Bytes song(soundsinth::chiptune::ETracker::kCompiledAt, 0);
    const uint8_t replayer[] = {0x21, 0xb3, 0x84, 0xc3, 0xef, 0x83};
    std::memcpy(song.data(), replayer, sizeof(replayer));
    song.insert(song.end(), m.begin(), m.end());
    const uint32_t sn = static_cast<uint32_t>(song.size());
    CHECK_EQ(soundsinth::chiptune::ETracker::sniff(song.data(), 512, sn), static_cast<int32_t>(soundsinth::chiptune::ETracker::kCompiledAt));
    CHECK(soundsinth::chiptune::sniff(song.data(), 512, sn));

    static soundsinth::chiptune::ETracker p;
    CHECK(p.open(m.data(), n));
    soundsinth::chiptune::SaaRegs r;
    p.frame(r);
    CHECK_EQ(r.r[0x08], 0x05); // номер тона ноты 24
    CHECK_EQ(r.r[0x10], 0x02); // октава 2 у канала 0
    CHECK_EQ(r.r[0x00], 0x05); // левый 5, правый 0
    CHECK_EQ(r.r[0x14], 0x01);
    CHECK_EQ(r.r[0x15], 0x01);
    CHECK_EQ(r.r[0x18], 0x96);
    CHECK_EQ(r.r[0x1c], 0x01);
    for (uint8_t level = 4; level >= 1; --level) {
        p.frame(r);
        CHECK_EQ(r.r[0x00], level);
    }
    // Сэмпл кончился без петли: канал молчит, тон и шум выключены.
    p.frame(r);
    CHECK(r.r[0x00] == 0 && r.r[0x14] == 0 && r.r[0x15] == 0);
    CHECK_EQ(p.loops(), 0u);
    // Следующая строка - код 0x51: конец позиций, петля.
    p.frame(r);
    CHECK_EQ(p.loops(), 1u);

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    soundsinth::io::MemoryByteSource src(song.data(), sn);
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error));
    if (t.player != nullptr) {
        CHECK_EQ(t.player->info().count, 1u);
        CHECK(t.player->info().chips[0].kind == soundsinth::vgm::Chip::Saa1099);
        CHECK(std::strcmp(t.format, "COP") == 0);
        // Петля видна на 7-м кадре прохода, второй раз - на 13-м.
        CHECK_EQ(t.frames, 13u + soundsinth::vgm::kFadeFrames / 882u);
    }
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// Записи кадра TurboSound FM: (чип, регистр, значение) строкой.
struct TfmLog {
    std::vector<uint32_t> w;
    static void put(void* self, uint32_t chip, uint8_t reg, uint8_t val) { static_cast<TfmLog*>(self)->w.push_back(chip << 16 | reg << 8 | val); }
};

// TFD: кадр 0 - частота и ключ канала 0 чипа 0, кадр 1 - запись во второй
// чип, затем пустые кадры; 150 маркеров - 149 кадров (последний не играется).
void test_tfd() {
    Bytes b = {'T', 'F', 'M', 'D', 0, 0, 0, 0xff, 0xa4, 0x22, 0xa0, 0x69, 0x28, 0xf0, 0xff, 0xfd, 0xa4, 0x11};
    for (uint32_t i = 0; i < 148; ++i)
        b.push_back(0xff);
    b.push_back(0xfb);
    static soundsinth::chiptune::Tfd p;
    CHECK(p.open(b.data(), static_cast<uint32_t>(b.size())));
    TfmLog log;
    const soundsinth::chiptune::TfmSink sink{&log, &TfmLog::put};
    p.frame(sink);
    CHECK(log.w == std::vector<uint32_t>({0x00a422u, 0x00a069u, 0x0028f0u}));
    log.w.clear();
    p.frame(sink);
    CHECK(log.w == std::vector<uint32_t>({0x01a411u}));
    for (uint32_t i = 2; i < 149; ++i)
        p.frame(sink);
    CHECK_EQ(p.loops(), 0u);
    log.w.clear();
    p.frame(sink); // кадр 149 - снова кадр 0
    CHECK_EQ(p.loops(), 1u);
    CHECK_EQ(log.w.size(), 3u);
}

// TFC: канал 0 - пустой кадр, кадр с ключом и частотой (флаги 0x81: ключ
// выкл., частота, ключ вкл.), пропуск 2 кадров, конец; канал 3 (второй
// чип) - ключ своим номером 4.
void test_tfc() {
    Bytes b(0x22, 0);
    std::memcpy(b.data(), "TFMcom1.1", 9);
    b[9] = 50;
    b.insert(b.end(), {'T', 0, 'A', 0, 0});
    const uint32_t ch0 = static_cast<uint32_t>(b.size());
    b.insert(b.end(), {0x00, 0x81, 0x22, 0x69, 0xfe, 0x7f});
    const uint32_t ch3 = static_cast<uint32_t>(b.size());
    b.insert(b.end(), {0x80, 0x7f});
    put16(b, 10, ch0);
    put16(b, 16, ch3);
    while (b.size() < 43)
        b.push_back(0x7f);
    static soundsinth::chiptune::Tfc p;
    CHECK(p.open(b.data(), static_cast<uint32_t>(b.size())));
    CHECK_EQ(p.rate(), 50u);
    CHECK(std::strcmp(p.text().title, "T") == 0 && std::strcmp(p.text().author, "A") == 0);
    TfmLog log;
    const soundsinth::chiptune::TfmSink sink{&log, &TfmLog::put};
    p.frame(sink);
    CHECK(log.w == std::vector<uint32_t>({0x012804u, 0x0128f4u}));
    log.w.clear();
    p.frame(sink);
    CHECK(log.w == std::vector<uint32_t>({0x002800u, 0x00a422u, 0x00a069u, 0x0028f0u}));
    log.w.clear();
    p.frame(sink);
    p.frame(sink);
    CHECK(log.w.empty());
    CHECK_EQ(p.loops(), 0u);
    p.frame(sink); // 4 кадра - трек заново
    CHECK_EQ(p.loops(), 1u);

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    soundsinth::io::MemoryByteSource src(b.data(), static_cast<uint32_t>(b.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error));
    if (t.player != nullptr) {
        const soundsinth::vgm::Info& info = t.player->info();
        CHECK(info.count == 2u && info.chips[0].kind == soundsinth::vgm::Chip::Ym2203 && info.chips[1].second);
        CHECK(std::strcmp(t.format, "TFC") == 0);
        CHECK_EQ(t.version, 0x110);
        // Счётчик петли растёт в начале кадра нового прохода: 2 * 4 + 1.
        CHECK_EQ(t.frames, 9u + soundsinth::vgm::kFadeFrames / 882u);
    }
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// Модуль внутри файла: код перед ним, ложная подпись в тексте
// проигрывателя. Без поиска файл не модуль, с поиском - модуль за кодом;
// файл без модуля - отказ без причины.
void test_search() {
    Bytes f(300, 0xc3);
    const char decoy[] = "ProTracker 3.x player";
    f.insert(f.begin() + 100, decoy, decoy + sizeof(decoy) - 1);
    const Bytes code = f, m = module();
    f.insert(f.end(), m.begin(), m.end());

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    for (const bool search : {false, true}) {
        soundsinth::io::MemoryByteSource src(f.data(), static_cast<uint32_t>(f.size()));
        soundsinth::chiptune::Track t;
        const char* error = nullptr;
        CHECK_EQ(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error, nullptr, nullptr, search), search);
        if (!search || t.player == nullptr) continue;
        CHECK_EQ(t.version, 0x360);
        CHECK_EQ(t.at, static_cast<uint32_t>(code.size()));
        CHECK_EQ(t.frames, 6u + soundsinth::vgm::kFadeFrames / 882u);
    }
    soundsinth::io::MemoryByteSource src(code.data(), static_cast<uint32_t>(code.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(!soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error, nullptr, nullptr, true));
    CHECK(error == nullptr);
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// Hrust 1: первый байт 'A', литерал 'B', копия байта на 1 назад, конец
// потока, шесть последних байт. Биты: 1 | 0 00 111 | 0 11 00 0 0 0001111 -
// слова 0x8EC0 и 0x7800; слово берётся, как кончилось прежнее.
void test_hrust1() {
    const uint8_t block[] = {'H', 'R', 9, 0, 18, 0, '1', '2', '3', '4', '5', '6', 0xc0, 0x8e, 'A', 'B', 0x00, 0x78};
    static uint8_t out[soundsinth::chiptune::kUnpackMax];
    const char* name = nullptr;
    CHECK_EQ(soundsinth::chiptune::unpack(block, sizeof(block), out, &name), 9u);
    CHECK(std::memcmp(out, "ABB123456", 9) == 0);
    CHECK(std::strcmp(name, "Hrust 1") == 0);
    // Копия дальше распакованного - отказ.
    uint8_t bad[sizeof(block)];
    std::memcpy(bad, block, sizeof(block));
    bad[12] = 0x00; // 0x8E00: копия на 8 - 0 назад после двух байт
    CHECK_EQ(soundsinth::chiptune::unpack(bad, sizeof(bad), out, &name), 0u);
}

// MicroSpace: литералы 'A', 'B' и конец (бит 1, длина 3, байт 0xFF) - биты
// 0 0 1 11 00, слово 0x3800; пять последних байт. Блок переносится вперёд:
// поток с адреса Src.
void test_msp() {
    const uint8_t block[] = {'M', 'S', 'P', 'k', 0x0b, 0x80, 0x00, 0x80, 0, 0, 7, 0, 0, 0, 0x00, 0x38, 'A', 'B', 0xff, '1', '2', '3', '4', '5'};
    uint8_t ok[sizeof(block)];
    std::memcpy(ok, block, sizeof(block));
    ok[1] = 's'; // подпись "MsPk"
    static uint8_t out[soundsinth::chiptune::kUnpackMax];
    const char* name = nullptr;
    CHECK_EQ(soundsinth::chiptune::unpack(block, sizeof(block), out, &name), 0u);
    CHECK_EQ(soundsinth::chiptune::unpack(ok, sizeof(ok), out, &name), 7u);
    CHECK(std::memcmp(out, "AB12345", 7) == 0);
    CHECK(std::strcmp(name, "MicroSpace") == 0);
    ok[6] = 0x01; // адрес потока не сходится с концом блока
    CHECK_EQ(soundsinth::chiptune::unpack(ok, sizeof(ok), out, &name), 0u);
}

// LZS: код распаковщика (вместо любых байт - нули), перенос ldir на адрес
// первого байта потока; литералы "AB", три 'C', копия трёх байт на 5 назад,
// конец, хвост 'Z' как есть.
void test_lzs() {
    const uint8_t code[]   = {0xcd, 0,    0,    0,    0xed, 0x73, 0,    0,    0x21, 0,    0,    0x11, 0,    0,    0x01, 0,    0,    0xd5, 0xed,
                              0xb0, 0x21, 0,    0,    0x11, 0,    0,    0x01, 0,    0,    0xc9, 0xed, 0,    0x21, 0,    0,    0x11, 0,    0,
                              0x06, 0,    0x7e, 0xcb, 0x7f, 0x20, 0x1d, 0xe6, 0,    0x47, 0xed, 0x6f, 0xc6, 0,    0x4f, 0x23, 0x7b, 0x96, 0x23,
                              0xf9, 0x66, 0x6f, 0x7a, 0x98, 0x44, 0x67, 0x78, 0x06, 0,    0xed, 0xb0, 0x60, 0x69, 0x39, 0x18, 0xdf};
    const uint8_t stream[] = {0x82, 'A', 'B', 0xc0, 'C', 0x00, 0x05, 0x80, 'Z'};
    Bytes b(0x82, 0);
    std::memcpy(b.data(), code, sizeof(code));
    b[0x18] = 0x00, b[0x19] = 0x60; // куда переносится
    b[0x1b] = sizeof(stream), b[0x1c] = 0;
    b[0x1f] = 0xb0;                 // ldir
    b[0x21] = 0x00, b[0x22] = 0x60; // первый байт потока
    b.insert(b.end(), stream, stream + sizeof(stream));
    static uint8_t out[soundsinth::chiptune::kUnpackMax];
    const char* name = nullptr;
    CHECK_EQ(soundsinth::chiptune::unpack(b.data(), static_cast<uint32_t>(b.size()), out, &name), 9u);
    CHECK(std::memcmp(out, "ABCCCABCZ", 9) == 0);
    CHECK(std::strcmp(name, "ASC LZS") == 0);
    b[0x22] = 0x61; // перенос кончается не на потоке
    CHECK_EQ(soundsinth::chiptune::unpack(b.data(), static_cast<uint32_t>(b.size()), out, &name), 0u);
}

} // namespace

// PT2: позиция 0, паттерн 0 на 5 строк; нота 48 сэмплом 1 в канале A, B и C
// молчат. Сэмпл 1 - две строки, громкость 15, шум выключен.
Bytes pt2_module() {
    Bytes m(159, 0);
    m[0]                  = 3; // скорость
    m[1]                  = 1;
    m[3 + 2 * 1]          = 148; // сэмпл 1
    m[67]                 = 156; // орнамент 0
    m[99]                 = 133; // таблица паттернов = конец заголовка
    m[131]                = 0;
    m[132]                = 0xff;
    const uint8_t table[] = {139, 0, 146, 0, 146, 0};
    const uint8_t a[]     = {0xe1, 0x80 + 48, 0x70, 0x70, 0x70, 0x70, 0x00};
    const uint8_t bc[]    = {0x24, 0x70}; // ячейка и пропуск 4 строк
    const uint8_t smp[]   = {2, 0, 0x01, 0xf0, 0, 0x01, 0xf0, 0};
    const uint8_t orn[]   = {1, 0, 0};
    std::memcpy(&m[133], table, sizeof(table));
    std::memcpy(&m[139], a, sizeof(a));
    std::memcpy(&m[146], bc, sizeof(bc));
    std::memcpy(&m[148], smp, sizeof(smp));
    std::memcpy(&m[156], orn, sizeof(orn));
    return m;
}

// STC с той же музыкой: сэмпл 1 с 27, позиции с 126, орнамент 0 с 129,
// таблица паттернов с 162, потоки каналов с 170.
Bytes stc_module() {
    Bytes m(179, 0);
    const uint8_t head[] = {3, 126, 0, 129, 0, 162, 0};
    std::memcpy(&m[0], head, sizeof(head));
    m[27] = 1;
    for (uint32_t i = 0; i < 32; ++i) {
        m[28 + 3 * i] = 0x0f; // громкость 15
        m[29 + 3 * i] = 0x80; // шум выключен
    }
    const uint8_t pos[]   = {0, 1, 0};
    const uint8_t table[] = {1, 170, 0, 177, 0, 177, 0, 0xff};
    const uint8_t a[]     = {0x61, 48, 0x81, 0x81, 0x81, 0x81, 0xff};
    const uint8_t bc[]    = {0xa5, 0x81}; // пропуск 4 строк и пустая ячейка
    std::memcpy(&m[126], pos, sizeof(pos));
    std::memcpy(&m[162], table, sizeof(table));
    std::memcpy(&m[170], a, sizeof(a));
    std::memcpy(&m[177], bc, sizeof(bc));
    return m;
}

// Первый кадр, петля через 15 кадров и поиск модуля без подписи за 200
// байтами кода.
void test_pt2_stc() {
    const Bytes p2 = pt2_module(), st = stc_module();
    CHECK(soundsinth::chiptune::Pt2::sniff(p2.data(), static_cast<uint32_t>(p2.size())));
    CHECK(soundsinth::chiptune::Stc::sniff(st.data(), static_cast<uint32_t>(st.size())));
    CHECK(!soundsinth::chiptune::Stc::sniff(p2.data(), static_cast<uint32_t>(p2.size())));
    CHECK(!soundsinth::chiptune::Pt2::sniff(st.data(), static_cast<uint32_t>(st.size())));
    static soundsinth::chiptune::Pt2 a;
    static soundsinth::chiptune::Stc b;
    CHECK(a.open(p2.data(), static_cast<uint32_t>(p2.size())));
    CHECK(b.open(st.data(), static_cast<uint32_t>(st.size())));
    soundsinth::chiptune::ChipRegs ra, rb;
    a.frame(ra);
    b.frame(rb);
    CHECK_EQ(ra.r[0] | ra.r[1] << 8, static_cast<int>(soundsinth::chiptune::kProTracker2[48]));
    CHECK_EQ(rb.r[0] | rb.r[1] << 8, static_cast<int>(soundsinth::chiptune::kSoundTracker[48]));
    for (const soundsinth::chiptune::ChipRegs* r : {&ra, &rb}) {
        CHECK_EQ(r->r[7], 0x08); // шум A выключен, B и C - тон и шум включены, громкость 0
        CHECK_EQ(r->r[8], 15);
        CHECK_EQ(r->r[9], 0);
        CHECK_EQ(r->r[10], 0);
    }
    for (uint32_t i = 1; i < 15; ++i) {
        CHECK_EQ(a.loops(), 0u);
        a.frame(ra);
        b.frame(rb);
    }
    CHECK_EQ(a.loops(), 1u);
    CHECK_EQ(b.loops(), 1u);

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    for (const Bytes* m : {&p2, &st}) {
        Bytes f(200, 0xc3);
        f.insert(f.end(), m->begin(), m->end());
        soundsinth::io::MemoryByteSource src(f.data(), static_cast<uint32_t>(f.size()));
        soundsinth::chiptune::Track t;
        const char* error = nullptr;
        CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error, nullptr, nullptr, true));
        CHECK_EQ(t.at, 200u);
        CHECK(std::strcmp(t.format, m == &p2 ? "PT2" : "STC") == 0);
        CHECK_EQ(t.frames, 2u * 15u + soundsinth::vgm::kFadeFrames / 882u); // два прохода и затухание
    }
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// ST1: сэмпл 1 громкостью 15 без шума, паттерн 1 в 32 строки по 3 кадра:
// строка 0 - C-4 сэмплом 1 в канале A, строка 1 - полутон без ноты при
// октаве 0 (нота -1, прижимается к 0) в канале B.
Bytes st1_module() {
    Bytes m(3585, 0);
    for (uint32_t i = 0; i < 32; ++i) {
        m[i]      = 0x0f;
        m[32 + i] = 0x80;
    }
    for (uint32_t i = 0; i < 256; ++i) {
        m[1950 + 2 * i] = 1;
    }
    m[3007]                = 3;
    m[3008]                = 0x20;
    const uint8_t row0[]   = {0x34, 0x10, 0};
    const uint8_t row1_b[] = {0x08, 0x10, 0};
    std::memcpy(&m[3009], row0, sizeof(row0));
    std::memcpy(&m[3009 + 9 + 3], row1_b, sizeof(row1_b));
    return m;
}

// ST3: сэмпл 0 с 0x100, таблица сэмплов с 0x190, орнамент с 0x1A0, его
// таблица с 0x1C0, позиции с 0x1D0, потоки с 0x1E0, таблица паттернов с
// 0x200; паттерн в 5 строк - C-4 в канале A.
Bytes st3_module() {
    Bytes m(0x300, 0);
    const uint8_t head[] = {3, 0xd0, 0x01, 0x90, 0x01, 0xc0, 0x01, 0x00, 0x02};
    std::memcpy(&m[0], head, sizeof(head));
    for (uint32_t i = 0; i < 32; ++i) {
        m[0x100 + 2 + 4 * i + 2] = 0x8f; // шум выключен, громкость 15
    }
    const uint8_t samples[] = {1, 0x00, 0x01}, orns[] = {1, 0xa0, 0x01}, pos[] = {1, 0, 0};
    const uint8_t a[]     = {0x60, 48, 0x81, 0x81, 0x81, 0x81, 0xff};
    const uint8_t bc[]    = {0xa5, 0x81};
    const uint8_t table[] = {0xe0, 0x01, 0xe8, 0x01, 0xe8, 0x01};
    std::memcpy(&m[0x190], samples, sizeof(samples));
    std::memcpy(&m[0x1c0], orns, sizeof(orns));
    std::memcpy(&m[0x1d0], pos, sizeof(pos));
    std::memcpy(&m[0x1e0], a, sizeof(a));
    std::memcpy(&m[0x1e8], bc, sizeof(bc));
    std::memcpy(&m[0x200], table, sizeof(table));
    return m;
}

// ST1 и ST3 через образ STC: первые кадры, петля, поиск за 200 байтами кода.
void test_st1_st3() {
    const Bytes s1 = st1_module(), s3 = st3_module();
    CHECK(soundsinth::chiptune::Stc::sniff_st1(s1.data(), static_cast<uint32_t>(s1.size())));
    CHECK(soundsinth::chiptune::Stc::sniff_st3(s3.data(), static_cast<uint32_t>(s3.size())));
    CHECK(!soundsinth::chiptune::Stc::sniff_st3(s1.data(), static_cast<uint32_t>(s1.size())));
    static soundsinth::chiptune::Stc a, b;
    static uint8_t img[2][soundsinth::chiptune::Stc::kImageMax];
    CHECK(a.open_st1(s1.data(), static_cast<uint32_t>(s1.size()), img[0]));
    CHECK(b.open_st3(s3.data(), static_cast<uint32_t>(s3.size()), img[1]));
    soundsinth::chiptune::ChipRegs ra, rb;
    a.frame(ra);
    b.frame(rb);
    CHECK_EQ(ra.r[0] | ra.r[1] << 8, static_cast<int>(soundsinth::chiptune::kSoundTracker[48]));
    CHECK_EQ(rb.r[0] | rb.r[1] << 8, static_cast<int>(soundsinth::chiptune::kSoundTracker[48]));
    CHECK_EQ(ra.r[8], 15);
    CHECK_EQ(rb.r[8], 15);
    for (uint32_t i = 1; i < 4; ++i) {
        a.frame(ra);
    }
    CHECK_EQ(ra.r[2] | ra.r[3] << 8, static_cast<int>(soundsinth::chiptune::kSoundTracker[0]));
    CHECK_EQ(ra.r[9], 15);
    for (uint32_t i = 1; i < 15; ++i) {
        b.frame(rb);
    }
    CHECK_EQ(b.loops(), 1u);

    // Петля сэмпла ST3 3:6: строки 0-5, дальше 2-5 по кругу; шум - ИЛИ каналов.
    Bytes sl  = s3;
    sl[0x100] = 3;
    sl[0x101] = 6;
    sl[0x1e8] = 0x60; // канал B - та же нота
    sl[0x1e9] = 48;
    sl[0x1ea] = 0x81;
    sl[0x202] = 0xe8;
    sl[0x204] = 0xeb;
    sl[0x1eb] = 0xa5;
    sl[0x1ec] = 0x81;
    for (uint32_t i = 0; i < 32; ++i) {
        sl[0x100 + 2 + 4 * i + 2] = static_cast<uint8_t>(i & 15u); // шум включён
        sl[0x100 + 2 + 4 * i + 3] = static_cast<uint8_t>(i);
    }
    CHECK(b.open_st3(sl.data(), static_cast<uint32_t>(sl.size()), img[1]));
    for (const int row : {0, 1, 2, 3, 4, 5, 2, 3, 4, 5, 2}) {
        b.frame(rb);
        CHECK_EQ(rb.r[8], row);
        CHECK_EQ(rb.r[6], row);
    }

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    for (const Bytes* m : {&s1, &s3}) {
        Bytes f(200, 0xc3);
        f.insert(f.end(), m->begin(), m->end());
        soundsinth::io::MemoryByteSource src(f.data(), static_cast<uint32_t>(f.size()));
        soundsinth::chiptune::Track t;
        const char* error = nullptr;
        CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error, nullptr, nullptr, true));
        CHECK_EQ(t.at, 200u);
        CHECK(std::strcmp(t.format, m == &s1 ? "ST1" : "ST3") == 0);
        const uint32_t loop = m == &s1 ? 32u * 3u : 15u;
        CHECK_EQ(t.frames, 2u * loop + soundsinth::vgm::kFadeFrames / 882u); // два прохода и затухание
    }
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// PT1: позиция - паттерн 0 в 5 строк, C-4 сэмплом 0 в канале A (громкость
// 15, шум выключен), B и C пустые. Таблица паттернов с 101, потоки с 107 и
// 114, сэмпл 0 с 120, орнамент 0 с 192 - модуль ровно 256 байт.
Bytes pt1_module() {
    Bytes m(256, 0);
    m[0]                  = 3;
    m[1]                  = 1;
    m[3]                  = 120;
    m[35]                 = 192;
    m[67]                 = 101;
    const uint8_t pos[]   = {0, 0xff};
    const uint8_t table[] = {107, 0, 114, 0, 114, 0};
    const uint8_t a[]     = {0x60, 48, 0x90, 0x90, 0x90, 0x90, 0xff};
    const uint8_t bc[]    = {0xb5, 0x90}; // пропуск 4 строк и пустая ячейка
    const uint8_t smp[]   = {1, 0, 0x0f, 0x80, 0};
    std::memcpy(&m[99], pos, sizeof(pos));
    std::memcpy(&m[101], table, sizeof(table));
    std::memcpy(&m[107], a, sizeof(a));
    std::memcpy(&m[114], bc, sizeof(bc));
    std::memcpy(&m[120], smp, sizeof(smp));
    return m;
}

// PT1: первый кадр, петля через 15 кадров, поиск за 200 байтами кода.
void test_pt1() {
    const Bytes m = pt1_module();
    CHECK(soundsinth::chiptune::Pt1::sniff(m.data(), static_cast<uint32_t>(m.size())));
    static soundsinth::chiptune::Pt1 a;
    CHECK(a.open(m.data(), static_cast<uint32_t>(m.size())));
    soundsinth::chiptune::ChipRegs r;
    a.frame(r);
    CHECK_EQ(r.r[0] | r.r[1] << 8, static_cast<int>(soundsinth::chiptune::kProTracker3St[48]));
    CHECK_EQ(r.r[7], 0x08);
    CHECK_EQ(r.r[8], 15);
    CHECK_EQ(r.r[9], 0);
    for (uint32_t i = 1; i < 15; ++i) {
        CHECK_EQ(a.loops(), 0u);
        a.frame(r);
    }
    CHECK_EQ(a.loops(), 1u);

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    Bytes f(200, 0xc3);
    f.insert(f.end(), m.begin(), m.end());
    soundsinth::io::MemoryByteSource src(f.data(), static_cast<uint32_t>(f.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error, nullptr, nullptr, true));
    CHECK_EQ(t.at, 200u);
    CHECK(std::strcmp(t.format, "PT1") == 0);
    CHECK_EQ(t.frames, 2u * 15u + soundsinth::vgm::kFadeFrames / 882u);
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// GTR 1.1 с адреса 0: позиция - паттерн 0 в 4 строки, C-4 сэмплом 0 в
// канале A (громкость 15, шум выключен), B и C пустые. Все записи таблиц
// заполнены (ZXTune отвергает больше одного нулевого адреса): потоки с 300 и
// 310, сэмпл с 320, орнамент в 98 строк с 1400 - модуль 1500 байт.
Bytes gtr_module() {
    Bytes m(1500, 0);
    m[0]     = 3;
    m[4]     = 0x11;
    m[0x125] = 1;
    for (uint32_t p = 0; p < 32; ++p) {
        const uint8_t entry[] = {44, 1, 54, 1, 54, 1}; // 300, 310, 310
        std::memcpy(&m[0x65 + 6 * p], entry, sizeof(entry));
    }
    for (uint32_t i = 0; i < 15; ++i) {
        m[0x27 + 2 * i]     = 64; // 320
        m[0x27 + 2 * i + 1] = 1;
    }
    for (uint32_t i = 0; i < 16; ++i) {
        m[0x45 + 2 * i]     = 0x78; // 1400
        m[0x45 + 2 * i + 1] = 5;
    }
    const uint8_t a[]   = {0x60, 48, 0xd0, 0xd0, 0xd0, 0xff};
    const uint8_t bc[]  = {0x83, 0xd0}; // пропуск 3 строк и пустая ячейка
    const uint8_t smp[] = {0, 4, 15, 0x40, 0, 0};
    std::memcpy(&m[300], a, sizeof(a));
    std::memcpy(&m[310], bc, sizeof(bc));
    std::memcpy(&m[320], smp, sizeof(smp));
    m[1401] = 98;
    return m;
}

// GTR: первый кадр, петля через 12 кадров, поиск за 200 байтами кода.
void test_gtr() {
    const Bytes m = gtr_module();
    CHECK(soundsinth::chiptune::Gtr::sniff(m.data(), static_cast<uint32_t>(m.size())));
    static soundsinth::chiptune::Gtr a;
    CHECK(a.open(m.data(), static_cast<uint32_t>(m.size())));
    soundsinth::chiptune::ChipRegs r;
    a.frame(r);
    CHECK_EQ(r.r[0] | r.r[1] << 8, static_cast<int>(soundsinth::chiptune::kProTracker3St[48]));
    CHECK_EQ(r.r[7], 0x3e); // A: шум выключен; B, C молчат - тон и шум выключены
    CHECK_EQ(r.r[8], 15);
    CHECK_EQ(r.r[6], 0);
    for (uint32_t i = 1; i < 12; ++i) {
        CHECK_EQ(a.loops(), 0u);
        a.frame(r);
    }
    CHECK_EQ(a.loops(), 1u);

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    Bytes f(200, 0xc3);
    f.insert(f.end(), m.begin(), m.end());
    soundsinth::io::MemoryByteSource src(f.data(), static_cast<uint32_t>(f.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error, nullptr, nullptr, true));
    CHECK_EQ(t.at, 200u);
    CHECK(std::strcmp(t.format, "GTR") == 0);
    CHECK_EQ(t.version, 0x110);
    CHECK_EQ(t.frames, 2u * 12u + soundsinth::vgm::kFadeFrames / 882u);
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// PSM: позиция - паттерн 0 (темп 3) в 5 строк, C-4 громкостью 15 сэмплом 0
// (петля на себя, шум выключен) в канале A, B и C пустые. Позиции с 8,
// таблица сэмплов с 12, сэмпл с 14, орнаментов нет, таблица паттернов с
// 0x20, потоки с 0x77 и 0x7E - модуль ровно 0x80 байт.
Bytes psm_module() {
    Bytes m(0x80, 0);
    const uint8_t head[] = {0x08, 0, 12, 0, 0x20, 0, 0x20, 0};
    const uint8_t pos[]  = {0, 0, 0xff, 0xff};
    const uint8_t smp[]  = {14, 0, 0, 0x20, 0x8f, 0, 0}; // таблица и сэмпл: 1 строка, петля на 0
    const uint8_t pat[]  = {3, 0x77, 0, 0x7e, 0, 0x7e, 0};
    const uint8_t a[]    = {0x9f, 0x00, 0x90, 0x90, 0x90, 0x90, 0xfc};
    const uint8_t bc[]   = {0xbc, 0x90}; // пропуск 4 строк и пустая ячейка
    std::memcpy(&m[0], head, sizeof(head));
    std::memcpy(&m[8], pos, sizeof(pos));
    std::memcpy(&m[12], smp, sizeof(smp));
    std::memcpy(&m[0x20], pat, sizeof(pat));
    std::memcpy(&m[0x77], a, sizeof(a));
    std::memcpy(&m[0x7e], bc, sizeof(bc));
    return m;
}

// PSM: первый кадр, петля через 15 кадров, поиск за 200 байтами кода.
void test_psm() {
    const Bytes m = psm_module();
    CHECK(soundsinth::chiptune::Psm::sniff(m.data(), static_cast<uint32_t>(m.size())));
    static soundsinth::chiptune::Psm a;
    CHECK(a.open(m.data(), static_cast<uint32_t>(m.size())));
    soundsinth::chiptune::ChipRegs r;
    a.frame(r);
    CHECK_EQ(r.r[0] | r.r[1] << 8, static_cast<int>(soundsinth::chiptune::kProSoundMaker[48]));
    CHECK_EQ(r.r[7], 0x38); // шум всех каналов выключен, тон включён
    CHECK_EQ(r.r[8], 15);
    CHECK_EQ(r.r[9], 0);
    for (uint32_t i = 1; i < 15; ++i) {
        CHECK_EQ(a.loops(), 0u);
        a.frame(r);
    }
    CHECK_EQ(a.loops(), 1u);

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    Bytes f(200, 0xc3);
    f.insert(f.end(), m.begin(), m.end());
    soundsinth::io::MemoryByteSource src(f.data(), static_cast<uint32_t>(f.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error, nullptr, nullptr, true));
    CHECK_EQ(t.at, 200u);
    CHECK(std::strcmp(t.format, "PSM") == 0);
    CHECK_EQ(t.frames, 2u * 15u + soundsinth::vgm::kFadeFrames / 882u);
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// FTC с базой 0: позиция - паттерн 0 в 5 строк, C-4 громкостью 15 сэмплом
// 0 (шум выключен) в канале A, B и C пустые. Позиции с 212, таблица
// паттернов с 216 (за ней 0xFFFF и данные с 224 - отсюда база), сэмпл с
// 240, орнамент с 248 - модуль 257 байт.
Bytes ftc_module() {
    Bytes m(257, 0);
    m[0x45] = 3;
    m[0x4b] = 216;
    for (uint32_t i = 0; i < 32; ++i) {
        m[0x52 + 2 * i] = 240;
    }
    for (uint32_t i = 0; i < 33; ++i) {
        m[0x92 + 2 * i] = 248;
    }
    const uint8_t pos[]   = {0, 0, 0xff, 0};
    const uint8_t table[] = {224, 0, 231, 0, 231, 0, 0xff, 0xff};
    const uint8_t a[]     = {0x2f, 0x90, 0x40, 0x40, 0x40, 0x40, 0xff};
    const uint8_t smp[]   = {0, 0, 0, 0x40, 0, 0, 0x0f, 0}; // 1 строка: шум выключен, громкость 15
    const uint8_t orn[]   = {2, 0, 0};                      // хранится 3 строки, играется 1
    std::memcpy(&m[212], pos, sizeof(pos));
    std::memcpy(&m[216], table, sizeof(table));
    std::memcpy(&m[224], a, sizeof(a));
    m[231] = 0x44; // B и C: пустая ячейка и пропуск 4 строк
    std::memcpy(&m[240], smp, sizeof(smp));
    std::memcpy(&m[248], orn, sizeof(orn));
    return m;
}

// FTC: первый кадр (R13 = 0 - огибающая с начала помечена), петля через 15
// кадров, поиск за 200 байтами кода.
void test_ftc() {
    const Bytes m = ftc_module();
    CHECK(soundsinth::chiptune::Ftc::sniff(m.data(), static_cast<uint32_t>(m.size())));
    static soundsinth::chiptune::Ftc a;
    CHECK(a.open(m.data(), static_cast<uint32_t>(m.size())));
    soundsinth::chiptune::ChipRegs r;
    a.frame(r);
    CHECK_EQ(r.r[0] | r.r[1] << 8, static_cast<int>(soundsinth::chiptune::kProTracker2[48]));
    CHECK_EQ(r.r[7], 0x3e); // A: шум выключен; B, C молчат
    CHECK_EQ(r.r[8], 15);
    CHECK(r.env);
    CHECK_EQ(r.r[13], 0);
    for (uint32_t i = 1; i < 15; ++i) {
        CHECK_EQ(a.loops(), 0u);
        a.frame(r);
    }
    CHECK_EQ(a.loops(), 1u);

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    Bytes f(200, 0xc3);
    f.insert(f.end(), m.begin(), m.end());
    soundsinth::io::MemoryByteSource src(f.data(), static_cast<uint32_t>(f.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error, nullptr, nullptr, true));
    CHECK_EQ(t.at, 200u);
    CHECK(std::strcmp(t.format, "FTC") == 0);
    CHECK_EQ(t.frames, 2u * 15u + soundsinth::vgm::kFadeFrames / 882u);
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// PSC без идентификатора (адреса от начала своих таблиц): позиция -
// паттерн в 5 строк, C-4 громкостью 15 сэмплом 0 (петля на себя, шум
// выключен) в канале A, B и C пустые. Таблица сэмплов с 0x4C, орнаментов с
// 0x50, сэмпл с 0x55, орнамент с 0x5B, потоки с 0x60 и 0x67, позиции с
// 0x300 - модуль 0x310 байт.
Bytes psc_module() {
    Bytes m(0x310, 0);
    const uint8_t head[] = {0x54, 0, 0x00, 0x03, 3, 0x50, 0, 0x09, 0, 0x09, 0, 0x0b, 0, 0x0b, 0};
    const uint8_t smp[]  = {0, 0, 0, 0x0f, 0x18, 0}; // петля на себя, огибающая выключена, шум выключен
    const uint8_t a[]    = {0x66, 0x30, 0xc0, 0xc0, 0xc0, 0xc0, 0xc0};
    const uint8_t pos[]  = {0, 5, 0x60, 0, 0x67, 0, 0x67, 0, 0, 0xff, 0, 0};
    std::memcpy(&m[0x45], head, sizeof(head));
    std::memcpy(&m[0x55], smp, sizeof(smp));
    std::memcpy(&m[0x60], a, sizeof(a));
    m[0x67] = 0xc4; // B и C: пустая ячейка и пропуск 4 строк
    std::memcpy(&m[0x300], pos, sizeof(pos));
    return m;
}

// PSC: первый кадр, петля через 15 кадров, поиск за 200 байтами кода.
void test_psc() {
    const Bytes m = psc_module();
    CHECK(soundsinth::chiptune::Psc::sniff(m.data(), static_cast<uint32_t>(m.size())));
    static soundsinth::chiptune::Psc a;
    CHECK(a.open(m.data(), static_cast<uint32_t>(m.size())));
    soundsinth::chiptune::ChipRegs r;
    a.frame(r);
    CHECK_EQ(r.r[0] | r.r[1] << 8, static_cast<int>(soundsinth::chiptune::kAsm[48]));
    CHECK_EQ(r.r[7], 0x08); // A: шум выключен; B, C молчат громкостью
    CHECK_EQ(r.r[8], 15);
    CHECK_EQ(r.r[9], 0);
    for (uint32_t i = 1; i < 15; ++i) {
        CHECK_EQ(a.loops(), 0u);
        a.frame(r);
    }
    CHECK_EQ(a.loops(), 1u);

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    Bytes f(200, 0xc3);
    f.insert(f.end(), m.begin(), m.end());
    soundsinth::io::MemoryByteSource src(f.data(), static_cast<uint32_t>(f.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error, nullptr, nullptr, true));
    CHECK_EQ(t.at, 200u);
    CHECK(std::strcmp(t.format, "PSC") == 0);
    CHECK_EQ(t.frames, 2u * 15u + soundsinth::vgm::kFadeFrames / 882u);
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// TFE (1.3+): образ 4 341 209 байт, сжатый RLE (литерал; серия - литерал,
// 0x80 и счётчик всей серии по 7 бит). Темпы 3/3, позиция - паттерн 0 в 4
// строки: C-4 громкостью 31 инструментом 1 в канале 0.
Bytes tfe_module() {
    Bytes img(0x3dd9 + 256u * 6u * 11u * 256u, 0);
    const char sign[] = "TFMfmtV2";
    std::memcpy(&img[0], sign, 8);
    img[8] = img[9]     = 3; // темпы
    img[10]             = 1; // чередование
    img[0x0b]           = 1; // позиций
    img[0x0d]           = 7; // даты: 2007-01-01
    img[0x0e]           = 0x08;
    img[0x0f]           = 7;
    img[0x10]           = 0x08;
    img[0x1303]         = 7; // инструмент 1: алгоритм 7, все операторы несущие
    img[0x3cd9]         = 4; // длина паттерна 0
    const uint32_t row0 = 0x3dd9;
    img[row0]           = static_cast<uint8_t>((48 + 12) ^ 0xff); // нота
    img[row0 + 256]     = 31;                                     // громкость
    img[row0 + 512]     = 1;                                      // инструмент
    Bytes out(img.begin(), img.begin() + 8);
    for (size_t p = 8; p < img.size();) {
        size_t run = 1;
        while (p + run < img.size() && img[p + run] == img[p]) {
            ++run;
        }
        out.push_back(img[p]);
        if (img[p] == 0x80) {
            out.push_back(0x80); // литерал 0x80 - счётчик 0
            ++p;
            continue;
        }
        if (run < 3) {
            ++p;
            continue;
        }
        out.push_back(0x80);
        for (size_t n = run;; n >>= 7) {
            out.push_back(static_cast<uint8_t>((n & 0x7f) | (n >> 7 == 0 ? 0x80 : 0)));
            if (n >> 7 == 0) break;
        }
        p += run;
    }
    out.resize(out.size() < 256 ? 256 : out.size(), 0); // шаблон ZXTune - от 128 байт, хвост за образом не читается
    return out;
}

// TFE: первый кадр - key off, инструмент, key on, частота; петля через 12
// кадров; загрузка с меткой формата.
void test_tfe() {
    const Bytes m = tfe_module();
    CHECK(soundsinth::chiptune::Tfe::sniff(m.data(), static_cast<uint32_t>(m.size())));
    const uint32_t need = soundsinth::chiptune::Tfe::need(m.data(), static_cast<uint32_t>(m.size()));
    CHECK_EQ(need, 0x3dd9u + 6u * 11u * 4u);
    std::vector<uint8_t> buf(need);
    static soundsinth::chiptune::Tfe a;
    CHECK(a.open(m.data(), static_cast<uint32_t>(m.size()), buf.data(), need));
    struct Write {
        uint32_t chip;
        uint8_t reg, val;
    };
    std::vector<Write> w;
    const soundsinth::chiptune::TfmSink sink{
        &w, [](void* self, uint32_t chip, uint8_t reg, uint8_t val) { static_cast<std::vector<Write>*>(self)->push_back({chip, reg, val}); }};
    a.frame(sink);
    CHECK(w.size() > 4u);
    CHECK(w[0].chip == 0 && w[0].reg == 0x28 && w[0].val == 0x00); // key off
    bool key_on = false, hi = false, lo = false;
    for (const Write& x : w) {
        key_on = key_on || (x.reg == 0x28 && x.val == 0xf0);
        hi     = hi || (x.reg == 0xa4 && x.val == 4 * 8 + (707 >> 8)); // октава 4, F-number 707
        lo     = lo || (x.reg == 0xa0 && x.val == (707 & 0xff));
    }
    CHECK(key_on && hi && lo);
    for (uint32_t i = 1; i < 12; ++i) {
        CHECK_EQ(a.loops(), 0u);
        a.frame(sink);
    }
    CHECK_EQ(a.loops(), 1u);

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    soundsinth::io::MemoryByteSource src(m.data(), static_cast<uint32_t>(m.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error));
    CHECK(std::strcmp(t.format, "TFE") == 0);
    CHECK_EQ(t.frames, 2u * 12u + soundsinth::vgm::kFadeFrames / 882u);
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// Поток -lh5- из блоков с деревом команд из одного литерала: блок на
// серию одинаковых байт; биты со старшего.
Bytes lh5_runs(const std::vector<std::pair<uint32_t, uint8_t>>& runs) {
    Bytes out;
    uint32_t acc = 0, bits = 0;
    auto put = [&](uint32_t v, uint32_t n) {
        for (uint32_t i = n; i-- != 0;) {
            acc = acc << 1 | ((v >> i) & 1u);
            if (++bits == 8) {
                out.push_back(static_cast<uint8_t>(acc));
                acc = bits = 0;
            }
        }
    };
    for (const auto& r : runs) {
        put(r.first, 16); // команд в блоке
        put(0, 5);        // вспомогательное дерево: один символ
        put(0, 5);
        put(0, 9); // дерево команд: один символ - литерал
        put(r.second, 9);
        put(0, 4); // дерево позиции: один символ
        put(0, 4);
    }
    if (bits != 0) put(0, 8 - bits);
    return out;
}

// Испорченный -lh5-: дерево из одного символа 31 даёт длину кода 29 (больше
// 24) - отказ, без записи за массивы; случайные потоки - вывод не длиннее
// cap, канарейки вокруг вывода и таблиц целы.
void test_lh5_corrupt() {
    using soundsinth::chiptune::Lh5Work;
    struct Guarded {
        uint8_t before[16];
        Lh5Work work;
        uint8_t out[4096];
        uint8_t after[16];
    };
    static Guarded g;
    auto canaries = [] {
        bool ok = true;
        for (uint32_t i = 0; i < 16; ++i) {
            ok = ok && g.before[i] == 0xa5 && g.after[i] == 0xa5;
        }
        return ok;
    };
    std::memset(g.before, 0xa5, sizeof(g.before));
    std::memset(g.after, 0xa5, sizeof(g.after));
    // Блок из 1 команды; вспомогательное дерево - один символ 31; дерево
    // команд - 1 длина кодом этого дерева.
    Bytes bad;
    uint32_t acc = 0, bits = 0;
    auto put = [&](uint32_t v, uint32_t n) {
        for (uint32_t i = n; i-- != 0;) {
            acc = acc << 1 | ((v >> i) & 1u);
            if (++bits == 8) {
                bad.push_back(static_cast<uint8_t>(acc));
                acc = bits = 0;
            }
        }
    };
    put(1, 16);
    put(0, 5);
    put(31, 5);
    put(1, 9);
    put(0, 8 - bits);
    CHECK_EQ(soundsinth::chiptune::lh5_unpack(bad.data(), static_cast<uint32_t>(bad.size()), g.out, sizeof(g.out), g.work), 0u);
    CHECK(canaries());
    uint32_t seed = 1;
    Bytes noise(512);
    for (uint32_t k = 0; k < 2000; ++k) {
        for (uint8_t& b : noise) {
            seed = seed * 1103515245u + 12345u;
            b    = static_cast<uint8_t>(seed >> 16);
        }
        const uint32_t n = soundsinth::chiptune::lh5_unpack(noise.data(), static_cast<uint32_t>(noise.size()), g.out, sizeof(g.out), g.work);
        CHECK(n <= sizeof(g.out));
    }
    CHECK(canaries());
}

// PSG: записи до первого кадра теряются, 0xFE n - 4n кадров, записи - в
// последний из них; петля - с кадра 0. YM3b: петля в BE32 за кадрами.
// VTX: -lh5- после строк, R13 = 0xFF не пишется. AYC: литералы и ссылка на
// позицию кольца с наложением.
void test_dump() {
    using soundsinth::chiptune::Dump;
    static Dump a;
    soundsinth::chiptune::ChipRegs r;
    Bytes psg = {'P', 'S', 'G', 0x1a, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x10, 0xff, 0x00, 0x01, 0x0d, 0x08, 0xfe, 0x01, 0x01, 0x02, 0xff, 0xfd};
    CHECK(Dump::sniff(psg.data(), static_cast<uint32_t>(psg.size()), static_cast<uint32_t>(psg.size())));
    CHECK_EQ(Dump::need(psg.data(), static_cast<uint32_t>(psg.size())), 0u);
    CHECK(a.open(psg.data(), static_cast<uint32_t>(psg.size()), nullptr, 0, nullptr));
    a.frame(r);
    CHECK(r.r[0] == 1 && r.r[13] == 8 && r.env);
    for (uint32_t i = 1; i < 4; ++i) {
        a.frame(r);
        CHECK(!r.env && r.r[1] == 0);
    }
    a.frame(r);
    CHECK(r.r[0] == 1 && r.r[1] == 2);
    CHECK_EQ(a.loops(), 0u);
    a.frame(r);
    CHECK_EQ(a.loops(), 1u);

    Bytes ym = {'Y', 'M', '3', 'b'};
    for (uint32_t c = 0; c < 14; ++c) {
        for (uint32_t f = 0; f < 50; ++f) {
            ym.push_back(static_cast<uint8_t>(c == 13 ? (f == 0 ? 0x0e : 0xff) : c * 16 + f % 16));
        }
    }
    ym.insert(ym.end(), {0x07, 0, 0, 0}); // петля 7 в обратном порядке байт
    CHECK(a.open(ym.data(), static_cast<uint32_t>(ym.size()), nullptr, 0, nullptr));
    CHECK(a.kind() == Dump::Kind::Ym && a.frames() == 50);
    a.frame(r);
    CHECK(r.r[2] == 0x20 && r.r[13] == 0x0e && r.env);
    for (uint32_t i = 1; i < 50; ++i) {
        a.frame(r);
        CHECK(!r.env);
    }
    CHECK_EQ(a.loops(), 1u);
    a.frame(r);
    CHECK_EQ(r.r[4], 0x47u); // кадр 7

    constexpr uint32_t kFrames = 30;
    Bytes vtx                  = {'a', 'y', 1, 0, 0, 0x58, 0x0f, 0x1b, 0x00, 50, 0, 0, kFrames * 14 % 256, kFrames * 14 / 256, 0, 0, 'T', 0, 'A', 0, 0, 0, 0};
    std::vector<std::pair<uint32_t, uint8_t>> runs;
    for (uint32_t c = 0; c < 14; ++c) {
        runs.emplace_back(kFrames, static_cast<uint8_t>(c == 13 ? 0xff : c + 1));
    }
    const Bytes packed = lh5_runs(runs);
    vtx.insert(vtx.end(), packed.begin(), packed.end());
    CHECK(Dump::sniff(vtx.data(), static_cast<uint32_t>(vtx.size()), static_cast<uint32_t>(vtx.size())));
    const uint32_t need = Dump::need(vtx.data(), static_cast<uint32_t>(vtx.size()));
    CHECK_EQ(need, kFrames * 14);
    Bytes buf(need);
    static soundsinth::chiptune::Lh5Work work;
    CHECK(a.open(vtx.data(), static_cast<uint32_t>(vtx.size()), buf.data(), need, &work));
    CHECK(a.kind() == Dump::Kind::Vtx && a.frames() == kFrames && a.clock() == 1773400 && a.chip_type() == Dump::ChipType::Ay);
    char title[8];
    a.text(true, title, sizeof(title));
    CHECK(std::strcmp(title, "A") == 0);
    a.frame(r);
    CHECK(r.r[0] == 1 && r.r[12] == 13 && !r.env);

    // AYC 3 кадра: R0 - литерал 0x41 и ссылка на 2 с позиции 0, прочие -
    // три литерала; кольца по 256.
    Bytes ayc(50, 0);
    ayc[0] = 3;
    Bytes data;
    for (uint32_t c = 0; c < 14; ++c) {
        ayc[2 + 3 * c]               = 1;
        const uint32_t off           = 50u + static_cast<uint32_t>(data.size()) - 3u * c - 4u;
        ayc[3 + 3 * c]               = static_cast<uint8_t>(off);
        ayc[4 + 3 * c]               = static_cast<uint8_t>(off >> 8);
        const std::vector<uint8_t> v = c == 0 ? std::vector<uint8_t>{0x41, 0x80, 0xfe, 0x00} : std::vector<uint8_t>{static_cast<uint8_t>(c), 0x00, 2, 3};
        data.insert(data.end(), v.begin(), v.end());
    }
    for (uint32_t i = 0x2c; i < 50; ++i) {
        ayc[i] = 0xff;
    }
    ayc.insert(ayc.end(), data.begin(), data.end());
    CHECK(Dump::sniff(ayc.data(), static_cast<uint32_t>(ayc.size()), static_cast<uint32_t>(ayc.size())));
    Bytes abuf(Dump::need(ayc.data(), static_cast<uint32_t>(ayc.size())));
    CHECK(a.open(ayc.data(), static_cast<uint32_t>(ayc.size()), abuf.data(), static_cast<uint32_t>(abuf.size()), &work));
    a.frame(r);
    CHECK(r.r[0] == 0x41 && r.r[2] == 2);
    a.frame(r);
    a.frame(r);
    CHECK(r.r[0] == 0x41 && r.r[2] == 3 && a.loops() == 1);

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    soundsinth::io::MemoryByteSource src(vtx.data(), static_cast<uint32_t>(vtx.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error));
    CHECK(std::strcmp(t.format, "VTX") == 0);
    CHECK_EQ(t.frames, 2u * kFrames + soundsinth::vgm::kFadeFrames / 882u);
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// .ay: INIT - RET, PLAY пишет 15 в R8 через OUT (C) и включает бипер на
// 64 круга DJNZ (832 такта, около 10 отсчётов); длина 10 кадров.
// Указатели - BE16 со знаком от самого поля. ts - PLAY пишет 15 в R8
// второго AY TurboSound (0xFE в #FFFD) и возвращает выбор первому.
Bytes ay_with_code(const uint8_t* code, uint32_t n) {
    Bytes d(0x48, 0);
    std::memcpy(&d[0], "ZXAYEMUL", 8);
    auto p = [&d](uint32_t field, uint32_t to) {
        d[field]     = static_cast<uint8_t>((to - field) >> 8);
        d[field + 1] = static_cast<uint8_t>(to - field);
    };
    auto be = [&d](uint32_t at, uint32_t v) {
        d[at]     = static_cast<uint8_t>(v >> 8);
        d[at + 1] = static_cast<uint8_t>(v);
    };
    p(0x0c, 0x14); // автор "A"
    d[0x14] = 'A';
    p(0x0e, 0x16); // комментарий ""
    p(0x12, 0x18); // таблица песен
    p(0x18, 0x30); // название "T"
    d[0x30] = 'T';
    p(0x1a, 0x20); // данные песни
    be(0x24, 10);  // длина
    p(0x2a, 0x34); // SP, INIT, PLAY
    be(0x34, 0xf000);
    be(0x36, 0x8000);
    be(0x38, 0x8001);
    p(0x2c, 0x3a); // блоки
    be(0x3a, 0x8000);
    be(0x3c, n);
    p(0x3e, 0x48);
    d.insert(d.end(), code, code + n);
    return d;
}

Bytes ay_module(bool ts = false) {
    static const uint8_t beep[] = {0xc9, 0x01, 0xfd, 0xff, 0x3e, 0x08, 0xed, 0x79, 0x06, 0xbf, 0x3e, 0x0f, 0xed,
                                   0x79, 0x3e, 0x10, 0xd3, 0xfe, 0x06, 0x40, 0x10, 0xfe, 0xaf, 0xd3, 0xfe, 0xc9};
    static const uint8_t two[]  = {0xc9, 0x01, 0xfd, 0xff, 0x3e, 0xfe, 0xed, 0x79, 0x3e, 0x08, 0xed, 0x79, 0x06,
                                   0xbf, 0x3e, 0x0f, 0xed, 0x79, 0x06, 0xff, 0x3e, 0xff, 0xed, 0x79, 0xc9};
    return ts ? ay_with_code(two, sizeof(two)) : ay_with_code(beep, sizeof(beep));
}

// .ay: PLAY ставит канал A тоном с периодом period на полной громкости
// (R7 = 0x3E, R8 = 15, R0/R1).
Bytes ay_tone_module(uint32_t period) {
    const auto lo = static_cast<uint8_t>(period), hi = static_cast<uint8_t>(period >> 8);
    // reg, val: LD B,0xFF; LD A,reg; OUT (C),A; LD B,0xBF; LD A,val; OUT (C),A
    const uint8_t pairs[4][2] = {{7, 0x3e}, {8, 15}, {0, lo}, {1, hi}};
    std::vector<uint8_t> code = {0xc9, 0x0e, 0xfd};
    for (const auto& pr : pairs) {
        const uint8_t one[] = {0x06, 0xff, 0x3e, pr[0], 0xed, 0x79, 0x06, 0xbf, 0x3e, pr[1], 0xed, 0x79};
        code.insert(code.end(), one, one + sizeof(one));
    }
    code.push_back(0xc9);
    return ay_with_code(code.data(), static_cast<uint32_t>(code.size()));
}

// .ay: кадр 0 - INIT и HALT (INT уже прошло), с кадра 1 прерывание зовёт
// PLAY; бипер - переключение в 1 и обратно в 0. Загрузка - поток: метка
// AY, длина из заголовка, чип бипера рядом с AY.
// .ay с TurboSound: запись после выбора 0xFE идёт во второй AY (чип 3
// приёмника), журнал - пара AY.
void test_ayemul_turbosound() {
    const Bytes m = ay_module(true);
    static soundsinth::chiptune::AyEmul a;
    std::vector<uint8_t> mem(soundsinth::chiptune::AyEmul::kMemBytes);
    CHECK(a.open(m.data(), static_cast<uint32_t>(m.size()), mem.data()));
    struct Seen {
        uint32_t first, second, reg, val;
    } seen{};
    const soundsinth::chiptune::AySink sink{&seen, [](void* self, uint32_t, uint32_t chip_phase, uint8_t reg, uint8_t val) {
                                                auto& s             = *static_cast<Seen*>(self);
                                                const uint32_t chip = chip_phase & 0xffu; // выше - фаза записи
                                                if (chip == 3) {
                                                    ++s.second;
                                                    s.reg = reg;
                                                    s.val = val;
                                                } else if (chip == 0) {
                                                    ++s.first;
                                                }
                                            }};
    a.frame(sink);
    a.frame(sink);
    CHECK(a.ts_used() && seen.first == 0 && seen.second == 1 && seen.reg == 8 && seen.val == 15);

    auto* mm = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mm);
    soundsinth::io::MemoryByteSource src(m.data(), static_cast<uint32_t>(m.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mm, 0, false, t, &error));
    // Пара AY и дежурный бипер ZX (виден хосту, когда зазвучит).
    CHECK(t.player->info().count == 3u && t.player->info().chips[1].kind == soundsinth::vgm::Chip::Ay8910 && t.player->info().chips[1].second);
    CHECK(t.player->info().chips[2].kind == soundsinth::vgm::Chip::Beeper && t.player->info().chips[2].standby && !t.player->shown(2));
    soundsinth::memory::track_memory_destroy(*mm);
    delete mm;
}

// .ay Dual Core (PlayerVersion 16): песни 0 и 1 играют разом, длина - большей;
// нечётная последняя - одна. Песня - тон (период) или бипер (0); cpc - запись
// через порты CPC, AY 1 МГц.
struct DualSong {
    uint32_t period;
    uint8_t length;
    bool cpc;
};

Bytes ay_dual_module(const DualSong* songs, uint32_t n) {
    Bytes d;
    std::vector<uint32_t> at;
    for (uint32_t i = 0; i < n; ++i) {
        Bytes one = songs[i].period != 0 ? ay_tone_module(songs[i].period) : ay_module();
        // Адресация PPI: OUT в #F6xx до первой записи AY.
        if (songs[i].cpc) {
            static const uint8_t cpc[] = {0xc9, 0x01, 0x08, 0xf4, 0xed, 0x49, 0x01, 0xc0, 0xf6, 0xed, 0x49, 0x01, 0x00, 0xf6, 0xed, 0x49,
                                          0x01, 0x0f, 0xf4, 0xed, 0x49, 0x01, 0x80, 0xf6, 0xed, 0x49, 0x01, 0x00, 0xf6, 0xed, 0x49, 0xc9};
            one                        = ay_with_code(cpc, sizeof(cpc));
        }
        one[0x25] = songs[i].length;
        // Данные песни, указатели и код - одним куском: смещения внутри него.
        at.push_back(i == 0 ? 0x20u : static_cast<uint32_t>(d.size()));
        d.insert(d.end(), one.begin() + (i == 0 ? 0 : 0x20), one.end());
    }
    d[0x09]          = 16;
    d[0x10]          = static_cast<uint8_t>(n - 1);
    const auto table = static_cast<uint32_t>(d.size());
    d.resize(table + 4 * n);
    auto p = [&d](uint32_t field, uint32_t to) {
        d[field]     = static_cast<uint8_t>((to - field) >> 8);
        d[field + 1] = static_cast<uint8_t>(to - field);
    };
    p(0x12, table);
    for (uint32_t i = 0; i < n; ++i) {
        p(table + 4 * i, 0x30);
        p(table + 4 * i + 2, at[i]);
    }
    return d;
}

void test_ayemul_dual() {
    using soundsinth::vgm::Chip;
    struct Case {
        DualSong songs[3];
        uint32_t n, song, count, frames;
        Chip kinds[4];
        uint32_t clock, clock2; // частоты AY; второго нет - 0
        const char* system;
    };
    static constexpr Case kCases[] = {
        // Строй половин разный: AY 1.75 и 1.7734 МГц, кадр общий - 50 Гц.
        {{{249, 10, false}, {252, 20, false}, {249, 12, false}}, 3, 1, 3, 20, {Chip::Ay8910, Chip::Ay8910, Chip::Beeper}, 1750000, 1773400, "2 x ZX Spectrum"},
        {{{249, 10, false}, {252, 20, false}, {249, 12, false}}, 3, 2, 2, 12, {Chip::Ay8910, Chip::Beeper}, 1750000, 0, "Pentagon"},
        // Бипер и AY без нот - Spectrum 128.
        {{{0, 20, false}, {0, 10, false}}, 2, 0, 4, 20, {Chip::Ay8910, Chip::Ay8910, Chip::Beeper, Chip::Beeper}, 1773400, 1773400, "2 x ZX Spectrum"},
        {{{249, 10, false}, {1, 10, true}}, 2, 0, 3, 10, {Chip::Ay8910, Chip::Ay8910, Chip::Beeper}, 1750000, 1000000, "Amstrad CPC + ZX Spectrum"},
    };
    for (const Case& c : kCases) {
        const Bytes m = ay_dual_module(c.songs, c.n);
        auto* mm      = new soundsinth::memory::TrackMemory();
        soundsinth::memory::track_memory_create(*mm);
        soundsinth::io::MemoryByteSource src(m.data(), static_cast<uint32_t>(m.size()));
        soundsinth::chiptune::Track t;
        const char* error = nullptr;
        soundsinth::chiptune::SongPick pick;
        pick.song = static_cast<uint16_t>(c.song);
        CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mm, 0, false, t, &error, nullptr, nullptr, false, pick));
        CHECK_EQ(t.frames, c.frames + soundsinth::vgm::kFadeFrames / 882u);
        const auto& info = t.player->info();
        CHECK_EQ(info.count, c.count);
        for (uint32_t i = 0; i < info.count && i < c.count; ++i) {
            CHECK(info.chips[i].kind == c.kinds[i]);
            CHECK(info.chips[i].second == (i != 0 && c.kinds[i] == c.kinds[i - 1]));
        }
        if (c.clock2 != 0) CHECK_EQ(info.chips[1].clock, c.clock2);
        CHECK_EQ(info.chips[0].clock, c.clock);
        char system[32] = {};
        CHECK(t.player->tag(4, system, sizeof(system)) && std::strcmp(system, c.system) == 0);
        std::vector<int32_t> l(882), r(882);
        uint32_t blocks = 0;
        while (t.player->render_add(l.data(), r.data(), 882) && blocks < 10000) {
            ++blocks;
        }
        if (t.frame_centi_hz == 5000) CHECK_EQ(blocks, t.frames); // у Пентагона кадр длиннее блока
        soundsinth::memory::track_memory_destroy(*mm);
        delete mm;
    }
}

// MYM по ym2mym.c: 200 кадров (два фрагмента), R0 - номер кадра, R8 -
// громкость 15, R7 - тон A; во втором фрагменте R0 - ссылка на первый (10:
// смещение 0, 128 кадров). Поток кончается у конца файла; частота
// 1773400 (тон 4095 не звучит).
void test_mym() {
    using soundsinth::chiptune::ChipRegs;
    using soundsinth::chiptune::Dump;
    Bytes f      = {200, 0};
    uint32_t acc = 0, nbits = 0;
    auto put = [&](uint32_t v, uint32_t n) {
        for (uint32_t i = n; i-- != 0;) {
            acc = acc << 1 | ((v >> i) & 1u);
            if (++nbits == 8) {
                f.push_back(static_cast<uint8_t>(acc));
                acc = nbits = 0;
            }
        }
    };
    static constexpr uint8_t kBits[14] = {8, 4, 8, 4, 8, 4, 5, 8, 5, 5, 5, 8, 8, 8};
    for (uint32_t frag = 0; frag < 2; ++frag) {
        for (uint32_t r = 0; r < 14; ++r) {
            const bool raw = (r == 0 && frag == 0) || ((r == 7 || r == 8) && frag == 0);
            if (r == 0 && frag == 1) {
                put(1, 1);
                put(2, 2);   // ссылка
                put(0, 7);   // смещение от кадра 0
                put(127, 7); // 128 кадров
                continue;
            }
            if (!raw) {
                put(0, 1);
                continue;
            }
            put(1, 1);
            for (uint32_t row = 0; row < 128; ++row) {
                const uint32_t v = r == 0 ? row : r == 7 ? 0x3e : 15;
                if (r != 0 && row != 0) {
                    put(0, 1);
                    continue;
                }
                put(3, 2);
                put(v, kBits[r]);
            }
        }
    }
    if (nbits != 0) f.push_back(static_cast<uint8_t>(acc << (8 - nbits)));
    CHECK(Dump::sniff_mym(f.data(), static_cast<uint32_t>(f.size())));
    Bytes cut(f.begin(), f.begin() + static_cast<long>(f.size() / 2));
    CHECK(!Dump::sniff_mym(cut.data(), static_cast<uint32_t>(cut.size())));
    const uint32_t need = Dump::need(f.data(), static_cast<uint32_t>(f.size()));
    CHECK_EQ(need, 256u * 14u);
    Bytes buf(need);
    Dump d;
    CHECK(d.open(f.data(), static_cast<uint32_t>(f.size()), buf.data(), need, nullptr));
    CHECK(d.kind() == Dump::Kind::Mym && d.frames() == 200 && d.clock() == 1773400);
    ChipRegs r;
    bool ok = true;
    for (uint32_t row = 0; row < 200; ++row) {
        d.frame(r);
        ok = ok && r.r[0] == row % 128 && r.r[7] == 0x3e && r.r[8] == 15;
    }
    CHECK(ok);
}

void test_ayemul() {
    const Bytes m = ay_module();
    CHECK(soundsinth::chiptune::AyEmul::sniff(m.data(), static_cast<uint32_t>(m.size())));
    static soundsinth::chiptune::AyEmul a;
    std::vector<uint8_t> mem(soundsinth::chiptune::AyEmul::kMemBytes);
    CHECK(a.open(m.data(), static_cast<uint32_t>(m.size()), mem.data()));
    a.set_beeper(true);
    struct Seen {
        uint32_t count, sample, reg, val, beeps, loud, last;
    } seen{};
    const soundsinth::chiptune::AySink sink{&seen, [](void* self, uint32_t sample, uint32_t chip, uint8_t reg, uint8_t val) {
                                                auto& s = *static_cast<Seen*>(self);
                                                if (chip == 2) {
                                                    ++s.beeps;
                                                    s.loud += val == 1 ? 1u : 0u;
                                                    s.last  = val;
                                                    return;
                                                }
                                                ++s.count;
                                                s.sample = sample;
                                                s.reg    = reg;
                                                s.val    = val;
                                            }};
    a.frame(sink);
    CHECK_EQ(seen.count, 0u);
    a.frame(sink);
    CHECK(seen.count == 1 && seen.reg == 8 && seen.val == 15 && seen.sample < 10);
    CHECK(seen.beeps >= 2 && seen.loud == 1 && seen.last == 0);
    char text[8];
    a.text(true, text, sizeof(text));
    CHECK(std::strcmp(text, "A") == 0);

    auto* mm = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mm);
    soundsinth::io::MemoryByteSource src(m.data(), static_cast<uint32_t>(m.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mm, 0, false, t, &error));
    CHECK(std::strcmp(t.format, "AY") == 0);
    CHECK_EQ(t.frames, 10u + soundsinth::vgm::kFadeFrames / 882u);
    CHECK_EQ(t.player->info().count, 2u);
    CHECK(t.player->info().chips[1].kind == soundsinth::vgm::Chip::Beeper && !t.player->shown(1));
    // Поток доигрывает до конца длины с затуханием.
    std::vector<int32_t> l(882), r(882);
    uint32_t blocks = 0;
    while (t.player->render_add(l.data(), r.data(), 882) && blocks < 10000) {
        ++blocks;
    }
    CHECK_EQ(blocks, t.frames);
    soundsinth::memory::track_memory_destroy(*mm);
    delete mm;
}

// .ay: машина по строю нот. A первой октавы под AY 1.75 МГц (период 249) -
// Пентагон: AY 1.75 МГц, кадр 71680 тактов (48.83 Гц); под 1.7734 МГц
// (период 252) - Spectrum 128: AY 1.7734 МГц, 50 Гц.
void test_ay_machine_by_tuning() {
    static soundsinth::chiptune::AyEmul a;
    std::vector<uint8_t> mem(soundsinth::chiptune::AyEmul::kMemBytes);
    const Bytes m = ay_tone_module(249);
    CHECK(a.open(m.data(), static_cast<uint32_t>(m.size()), mem.data()));
    a.set_frame_ticks(soundsinth::chiptune::AyEmul::kPentagonTicks);
    const soundsinth::chiptune::AySink none{nullptr, [](void*, uint32_t, uint32_t, uint8_t, uint8_t) {}};
    uint32_t samples = 0;
    for (uint32_t i = 0; i < 1000; ++i) {
        samples += a.period_samples();
        a.frame(none);
    }
    CHECK_EQ(samples, 903168u); // 71680 * 44100 / 3500000 * 1000

    struct Case {
        uint32_t period, ay_hz, centi;
        const char* system;
    };
    static constexpr Case kCases[] = {{249, 1750000, 4883, "Pentagon"}, {252, 1773400, 5000, "ZX Spectrum 128"}};
    for (const Case& c : kCases) {
        const Bytes mod = ay_tone_module(c.period);
        auto* mm        = new soundsinth::memory::TrackMemory();
        soundsinth::memory::track_memory_create(*mm);
        soundsinth::io::MemoryByteSource src(mod.data(), static_cast<uint32_t>(mod.size()));
        soundsinth::chiptune::Track t;
        const char* error = nullptr;
        CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mm, 0, false, t, &error));
        CHECK_EQ(t.player->info().chips[0].clock, c.ay_hz);
        CHECK_EQ(t.frame_centi_hz, c.centi);
        char system[24] = {};
        CHECK(t.player->tag(4, system, sizeof(system)) && std::strcmp(system, c.system) == 0); // GD3: система
        soundsinth::memory::track_memory_destroy(*mm);
        delete mm;
    }
}

// KSS MSX: INIT - RET, PLAY пишет 15 в R8 AY портами 0xA0/0xA1 и
// включает канал SCC записью в 0x988F.
Bytes kss_module() {
    Bytes d(0x10, 0);
    std::memcpy(&d[0], "KSCC", 4);
    const uint8_t code[] = {0xc9, 0x3e, 0x08, 0xd3, 0xa0, 0x3e, 0x0f, 0xd3, 0xa1, 0x3e, 0x01, 0x32, 0x8f, 0x98, 0xc9};
    d[0x05]              = 0x40; // загрузка 0x4000
    d[0x06]              = sizeof(code);
    d[0x09]              = 0x40; // INIT 0x4000
    d[0x0a]              = 0x01; // PLAY 0x4001
    d[0x0b]              = 0x40;
    d.insert(d.end(), code, code + sizeof(code));
    return d;
}

// KSS: кадр 0 - INIT, с кадра 1 PLAY свободному процессору; записи - AY и
// SCC (порт 3 K051649); загрузка - метка KSS, 3 минуты при 60 Гц.
void test_kss() {
    const Bytes m = kss_module();
    CHECK(soundsinth::chiptune::Kss::sniff(m.data(), static_cast<uint32_t>(m.size())));
    static soundsinth::chiptune::Kss k;
    std::vector<uint8_t> mem(soundsinth::chiptune::Kss::kMemBytes);
    CHECK(k.open_auto(m.data(), static_cast<uint32_t>(m.size()), mem.data()));
    CHECK_EQ(k.song(), 0u);
    Bytes seen;
    const soundsinth::chiptune::CmdSink sink{&seen, [](void* self, uint32_t, const uint8_t* bytes, uint32_t n) {
                                                 static_cast<Bytes*>(self)->insert(static_cast<Bytes*>(self)->end(), bytes, bytes + n);
                                             }};
    k.frame(sink);
    CHECK(seen.empty());
    k.frame(sink);
    // Громкость (регистр 8) - с фазой внутри отсчёта (kCmdAyPhase).
    CHECK(seen.size() == 8 && seen[3] < 32);
    const Bytes want = {0xd9, 0x08, 0x0f, seen.size() == 8 ? seen[3] : uint8_t{0}, 0xd2, 0x03, 0x00, 0x01};
    CHECK(seen == want);
    CHECK(k.chips() == (soundsinth::chiptune::Kss::kAy | soundsinth::chiptune::Kss::kScc));

    auto* mm = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mm);
    soundsinth::io::MemoryByteSource src(m.data(), static_cast<uint32_t>(m.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mm, 0, false, t, &error));
    CHECK(std::strcmp(t.format, "KSS") == 0);
    CHECK_EQ(t.frames, 60u * soundsinth::chiptune::Kss::kSeconds + soundsinth::vgm::kFadeFrames / 735u);
    CHECK_EQ(t.player->info().count, 2u);
    soundsinth::memory::track_memory_destroy(*mm);
    delete mm;
}

// INIT в вечном цикле: подбор песни кончается по занятому процессору.
void test_kss_stuck() {
    Bytes m = kss_module();
    m[0x10] = 0x18; // jr $
    m[0x11] = 0xfe;
    static soundsinth::chiptune::Kss k;
    std::vector<uint8_t> mem(soundsinth::chiptune::Kss::kMemBytes);
    uint32_t frames = 0;
    CHECK(k.open_auto(m.data(), static_cast<uint32_t>(m.size()), mem.data(), [](void* n) { ++*static_cast<uint32_t*>(n); }, &frames));
    CHECK_EQ(k.song(), 0u);
    CHECK(frames < 1000);
}

// SAP тип B, STEREO: INIT считает в десятичном режиме (0x19 + 0x28 = 0x47,
// 0x40 - 0x01 = 0x39) и пишет AUDF2, AUDF3, AUDCTL первого POKEY; PLAYER
// наращивает 0x80 и пишет его в AUDF1 первого и AUDC1 второго.
Bytes sap_module() {
    const char head[] = "SAP\r\nNAME \"t\"\r\nAUTHOR \"a\"\r\nTYPE B\r\nSTEREO\r\nINIT 2000\r\nPLAYER 2020\r\nTIME 00:02.000\r\n";
    Bytes d(head, head + sizeof(head) - 1);
    const uint8_t blk[] = {0xff, 0xff, 0x00, 0x20, 0x2f, 0x20};
    d.insert(d.end(), blk, blk + sizeof(blk));
    const uint8_t init[] = {0xf8, 0xa9, 0x19, 0x18, 0x69, 0x28, 0x8d, 0x02, 0xd2, 0x38, 0xa9, 0x40,
                            0xe9, 0x01, 0x8d, 0x04, 0xd2, 0xd8, 0xa9, 0xa5, 0x8d, 0x08, 0xd2, 0x60};
    const uint8_t play[] = {0xe6, 0x80, 0xa5, 0x80, 0x8d, 0x00, 0xd2, 0x8d, 0x11, 0xd2, 0x60};
    Bytes code(48, 0);
    std::memcpy(code.data(), init, sizeof(init));
    std::memcpy(code.data() + 0x20, play, sizeof(play));
    d.insert(d.end(), code.begin(), code.end());
    return d;
}

void put32(Bytes& f, uint32_t v) {
    for (uint32_t i = 0; i < 4; ++i) {
        f.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
}

// S98: без таблицы - YM2608 PC-98 с каналами 4-6, такт по умолчанию 10 мс;
// версия 3 - частоты, второй чип того же типа, петля и тег.
void test_s98() {
    using namespace soundsinth::vgm;
    auto convert = [](const Bytes& f, uint32_t cap, uint32_t& at) {
        Bytes log(cap);
        soundsinth::chiptune::detail::Writer w;
        w.out             = log.data();
        w.cap             = cap;
        const auto result = soundsinth::chiptune::s98_log(f.data(), static_cast<uint32_t>(f.size()), w, nullptr, nullptr);
        at                = w.at;
        if (w.at <= cap) log.resize(w.at);
        return result.error == nullptr ? log : Bytes{};
    };
    auto header = [](char version, uint32_t tag, uint32_t data, uint32_t loop, uint32_t devices) {
        Bytes f = {'S', '9', '8', static_cast<uint8_t>(version)};
        for (const uint32_t v : {0u, 0u, 0u, tag, data, loop, devices}) {
            put32(f, v);
        }
        return f;
    };
    uint32_t at          = 0;
    Bytes one            = header('1', 0, 0x20, 0, 0);
    const uint8_t body[] = {0x00, 0x28, 0xf4, 0xff, 0x01, 0xb4, 0xc0, 0xfe, 0x82, 0x01, 0xfd, 0x00, 0x28, 0x00};
    one.insert(one.end(), body, body + sizeof(body));
    CHECK(soundsinth::chiptune::s98_sniff(one.data(), static_cast<uint32_t>(one.size())));
    const Bytes a = convert(one, 0x400, at);
    Info info;
    CHECK(parse(a.data(), at, info));
    CHECK_EQ(info.count, 1u);
    CHECK(info.chips[0].kind == Chip::Ym2608);
    CHECK_EQ(info.chips[0].clock, 7987200u);
    CHECK_EQ(info.total_samples, 133u * 441u); // 1 + (130 + 2) тактов
    CHECK_EQ(info.loop_start, 0u);
    const uint8_t want[] = {0x56, 0x29, 0x80, 0x56, 0x28, 0xf4, 0x61, 0xb9, 0x01, 0x57, 0xb4, 0xc0};
    CHECK(std::memcmp(&a[info.data_start], want, sizeof(want)) == 0);

    Bytes three = header('3', 0x50 + 13, 0x50, 0x50 + 4, 3);
    for (const uint32_t v : {2u, 3993600u, 0u, 0u, 2u, 3993600u, 0u, 0u, 1u, 3993600u, 0u, 0u}) {
        put32(three, v);
    }
    const uint8_t music[] = {0x00, 0x07, 0x38, 0xff, 0x02, 0x07, 0x3e, 0xfe, 0x62, 0x04, 0x08, 0x0f, 0xfd};
    three.insert(three.end(), music, music + sizeof(music));
    for (const char* c = "[S98]title=\x8f\xee\nartist=Me\ngame=Game\n"; *c != 0; ++c) {
        three.push_back(static_cast<uint8_t>(*c));
    }
    three.push_back(0);
    const Bytes b = convert(three, 0x400, at);
    CHECK(parse(b.data(), at, info));
    CHECK_EQ(info.count, 3u);
    CHECK(info.chips[1].second && info.chips[1].cmd == 0xa5);
    CHECK(info.chips[2].kind == Chip::Ay8910 && info.chips[2].variant);
    CHECK_EQ(info.chips[2].clock, 1996800u);
    CHECK_EQ(info.total_samples, 101u * 441u);
    CHECK_EQ(info.loop_samples, 100u * 441u);
    const uint8_t looped[] = {0xa5, 0x07, 0x3e};
    CHECK(std::memcmp(&b[info.loop_start], looped, sizeof(looped)) == 0);
    const uint8_t* text = nullptr;
    uint32_t units      = 0;
    CHECK(gd3_field(b.data(), at, fmt::kGd3Title, &text, &units) && units == 4 && text[0] == 'G');
    CHECK(gd3_field(b.data(), at, fmt::kGd3Author, &text, &units) && units == 2 && text[0] == 'M');

    // Обрезанные и порченые: без выхода за данные; тесный журнал виден по at.
    for (uint32_t n = 0x20; n < three.size(); ++n) {
        convert(Bytes(three.begin(), three.begin() + n), 0x400, at);
        Bytes bad = three;
        bad[n]    = static_cast<uint8_t>(~bad[n]);
        convert(bad, 0x400, at);
    }
    convert(three, 0x140, at);
    CHECK(at > 0x140);
}

// SAP: первый период - состояние регистров после INIT (оба чипа) и первый
// PLAYER; второй - только записи PLAYER. Загрузка - метка SAP, пара POKEY
// по сторонам, длина по TIME плюс затухание.
// NSF: INIT складывает при флаге D (у 2A03 сложение двоичное), PLAY
// переключает окно 9000 на банк 1 и читает 4015; NSFe - те же поля кусками.
void test_nsf() {
    using soundsinth::chiptune::Nsf;
    Bytes prog(0x2000, 0);
    const uint8_t init[] = {0x85, 0x00, 0xf8, 0x18, 0xa9, 0x09, 0x69, 0x01, 0x8d, 0x00, 0x40, 0xa9, 0xf8, 0x8d, 0x03, 0x40, 0x60};
    const uint8_t play[] = {0xa9, 0x01, 0x8d, 0xf9, 0x5f, 0xad, 0x00, 0x90, 0x8d, 0x02, 0x40, 0xad,
                            0x15, 0x40, 0x8d, 0x06, 0x40, 0xa5, 0x00, 0x8d, 0x0a, 0x40, 0x60};
    std::memcpy(&prog[0], init, sizeof(init));
    std::memcpy(&prog[0x20], play, sizeof(play));
    prog[0x1000] = 0x77;
    Bytes nsf(0x80, 0);
    const uint8_t head[] = {'N', 'E', 'S', 'M', 0x1a, 1, 5, 2, 0x00, 0x80, 0x00, 0x80, 0x20, 0x80, 'G', 'a', 'm', 'e'};
    std::memcpy(&nsf[0], head, sizeof(head));
    nsf[0x6e] = 0xff; // 16639 мкс
    nsf[0x6f] = 0x40;
    nsf[0x71] = 5; // банк 5 - за концом: нули
    nsf.insert(nsf.end(), prog.begin(), prog.end());

    Bytes nsfe = {'N', 'S', 'F', 'E'};
    auto chunk = [&nsfe](const char* id, const Bytes& body) {
        for (uint32_t i = 0; i < 4; ++i) {
            nsfe.push_back(static_cast<uint8_t>(body.size() >> (8 * i)));
        }
        nsfe.insert(nsfe.end(), id, id + 4);
        nsfe.insert(nsfe.end(), body.begin(), body.end());
    };
    chunk("INFO", {0x00, 0x80, 0x00, 0x80, 0x20, 0x80, 0, 0, 5, 0});
    chunk("BANK", {0, 5, 0, 0, 0, 0, 0, 0});
    chunk("plst", {1, 0});
    chunk("tlbl", {'o', 'n', 'e', 0, 't', 'w', 'o', 0});
    chunk("time", {0xff, 0xff, 0xff, 0xff, 0x10, 0x27, 0, 0}); // -1 и 10 с
    chunk("auth", {'G', 'a', 'm', 'e', 0, 'M', 'e', 0});
    chunk("DATA", prog);
    chunk("NEND", {});

    static uint8_t mem[Nsf::kMemBytes];
    struct Log {
        uint8_t reg[0x80] = {};
        uint32_t writes   = 0;
    };
    for (const Bytes* f : {&nsf, &nsfe}) {
        Nsf s;
        CHECK(s.open(f->data(), static_cast<uint32_t>(f->size())));
        CHECK_EQ(s.song(), 1u);
        CHECK_EQ(s.songs(), 5u);
        CHECK_EQ(s.rate(), 60u);
        s.start(mem);
        Log log;
        const soundsinth::chiptune::CmdSink sink{&log, [](void* self, uint32_t, const uint8_t* b, uint32_t) {
                                                     auto& l             = *static_cast<Log*>(self);
                                                     l.reg[b[1] & 0x7fu] = b[2];
                                                     ++l.writes;
                                                 }};
        s.frame(sink);
        CHECK_EQ(log.reg[0], 0x0a);
        CHECK_EQ(log.reg[2], 0);
        s.frame(sink);
        CHECK_EQ(log.reg[2], 0x77);
        CHECK_EQ(log.reg[6], 1); // счётчик длины первого канала идёт
        CHECK_EQ(log.reg[0x0a], 1);
        const uint32_t before = log.writes;
        s.frame(sink);
        CHECK_EQ(log.writes, before + 2u); // из повторов пишется только период (4002, 4006): его меняет свип
    }
    Nsf s;
    CHECK(s.open(nsfe.data(), static_cast<uint32_t>(nsfe.size())));
    CHECK(std::strcmp(s.title(), "two") == 0);
    CHECK(std::strcmp(s.author(), "Me") == 0);
    CHECK_EQ(s.periods() / s.rate(), 10u);
    // Обрезанные и порченые: отказ или разбор без выхода за данные.
    for (uint32_t n = 0; n < 400; ++n) {
        const Bytes a(nsf.begin(), nsf.begin() + n), b(nsfe.begin(), nsfe.begin() + n);
        s.open(a.data(), n);
        s.open(b.data(), n);
    }
}

// Чипы картриджа NES: частота, размах против прямоугольника 2A03, счётчик
// длины MMC5, деление суммы N163 на число каналов.
struct CartTone {
    double hz;
    int32_t swing;
};
CartTone cart_tone(uint8_t chips, std::initializer_list<std::pair<uint8_t, uint8_t>> regs, uint32_t skip = 4410) {
    using soundsinth::chips::NesCart;
    static NesCart chip;
    static NesCart::Row row;
    chip.init(1789773, chips, 44100);
    for (const auto& [reg, v] : regs) {
        chip.write(reg, v);
    }
    std::vector<int16_t> out(skip + 44100);
    for (uint32_t i = 0; i < out.size(); i += 60) {
        const uint32_t left = static_cast<uint32_t>(out.size()) - i;
        chip.render(&row, &out[i], left < 60 ? left : 60);
    }
    const auto [lo, hi] = std::minmax_element(out.begin() + skip, out.end());
    const int32_t mid   = (*lo + *hi) / 2;
    uint32_t rises      = 0;
    for (uint32_t i = skip + 1; i < out.size(); ++i) {
        rises += out[i - 1] < mid && out[i] >= mid ? 1u : 0u;
    }
    return {static_cast<double>(rises), *hi - *lo};
}

void test_nes_cart() {
    using soundsinth::chips::NesCart;
    auto near                = [](double a, double b, double part) { return a > b * (1 - part) && a < b * (1 + part); };
    constexpr double kSquare = 4892 / 2.0;
    // VRC6: 1789773 / (16 * 254), пила - / (14 * 291); разряд 1 у 9003 - тон в 16 раз выше.
    CartTone t = cart_tone(NesCart::kVrc6, {{0x84, 0x7f}, {0x85, 0xfd}, {0x86, 0x80}});
    CHECK(near(t.hz, 440.4, 0.005) && near(t.swing, kSquare, 0.25));
    t = cart_tone(NesCart::kVrc6, {{0x8c, 0x2a}, {0x8d, 0x22}, {0x8e, 0x81}});
    CHECK(near(t.hz, 439.3, 0.005) && near(t.swing, kSquare * 31 / 15, 0.25));
    t = cart_tone(NesCart::kVrc6, {{0x87, 0x02}, {0x84, 0x7f}, {0x85, 0xf0}, {0x86, 0x8f}});
    CHECK(near(t.hz, 1789773.0 / 16 / 256, 0.005));
    CHECK(cart_tone(NesCart::kVrc6, {{0x84, 0x7f}, {0x85, 0xfd}, {0x86, 0x00}}).swing == 0);
    CHECK(cart_tone(NesCart::kVrc6, {{0x84, 0xff}, {0x85, 0xfd}, {0x86, 0x80}}).swing == 0); // режим постоянного уровня
    // MMC5: счётчик длины 10 шагов по 1/240 с; с остановом - тон без конца.
    t = cart_tone(NesCart::kMmc5, {{0xa5, 1}, {0x90, 0xbf}, {0x92, 0xfd}, {0x93, 0}});
    CHECK(near(t.hz, 440.4, 0.005) && near(t.swing, kSquare, 0.25));
    CHECK(cart_tone(NesCart::kMmc5, {{0xa5, 1}, {0x90, 0x9f}, {0x92, 0xfd}, {0x93, 0}}).swing == 0);
    // N163: волна 32 отсчёта, половина - 15; громкость канала - 15 дБ против 2A03.
    t = cart_tone(NesCart::kN163, {{0x00, 0xff},
                                   {0x01, 0xff},
                                   {0x02, 0xff},
                                   {0x03, 0xff},
                                   {0x04, 0xff},
                                   {0x05, 0xff},
                                   {0x06, 0xff},
                                   {0x07, 0xff},
                                   {0x78, 0xbd},
                                   {0x7a, 0x1e},
                                   {0x7c, 0xe0},
                                   {0x7e, 0x00},
                                   {0x7f, 0x0f}});
    CHECK(near(t.hz, 1789773.0 / 15 * 0x1ebd / 65536 / 32, 0.005) && near(t.swing, kSquare * 90 / 16, 0.25));
    t = cart_tone(NesCart::kN163, {{0x00, 0xff},
                                   {0x01, 0xff},
                                   {0x02, 0xff},
                                   {0x03, 0xff},
                                   {0x04, 0xff},
                                   {0x05, 0xff},
                                   {0x06, 0xff},
                                   {0x07, 0xff},
                                   {0x78, 0xbd},
                                   {0x7a, 0x1e},
                                   {0x7c, 0xe0},
                                   {0x7e, 0x00},
                                   {0x7f, 0x3f}});
    CHECK(near(t.hz, 1789773.0 / 60 * 0x1ebd / 65536 / 32, 0.005) && near(t.swing, kSquare * 90 / 64, 0.25));
    CHECK(cart_tone(NesCart::kN163, {{0xb0, 0x40}, {0x00, 0xff}, {0x7a, 0x10}, {0x7c, 0xe0}, {0x7f, 0x0f}}).swing == 0);
}

// Банки NSF: процессор читает их из файла, в память машины копируются только
// банки образца DMC - на его запуске и в конце кадра, если он ещё играет.
void test_nsf_banks() {
    using soundsinth::chiptune::Nsf;
    Bytes nsf(0x80 + 5 * 0x1000, 0);
    const uint8_t head[] = {'N', 'E', 'S', 'M', 0x1a, 1, 1, 1, 0x00, 0x80, 0x00, 0x80, 0x40, 0x80};
    std::memcpy(&nsf[0], head, sizeof(head));
    nsf[0x74]            = 2;                                                                  // C000
    const uint8_t init[] = {0xa9, 0x03, 0x8d, 0xfc, 0x5f,                                      // C000 - банк 3
                            0xa9, 0x00, 0x8d, 0x13, 0x40, 0xa9, 0x10, 0x8d, 0x15, 0x40,        // образец в 1 байт
                            0xa9, 0x04, 0x8d, 0xfc, 0x5f, 0xad, 0x00, 0xc0, 0x85, 0x10, 0x60}; // C000 - банк 4
    const uint8_t play[] = {0xa9, 0xff, 0x8d, 0x13, 0x40, 0xa9, 0x10, 0x8d, 0x15, 0x40, 0x60};
    std::memcpy(&nsf[0x80], init, sizeof(init));
    std::memcpy(&nsf[0xc0], play, sizeof(play));
    for (uint32_t bank = 2; bank < 5; ++bank) {
        nsf[0x80 + bank * 0x1000] = static_cast<uint8_t>(0x20 + bank);
    }
    static uint8_t mem[Nsf::kMemBytes];
    Nsf s;
    CHECK(s.open(nsf.data(), static_cast<uint32_t>(nsf.size())));
    s.start(mem);
    CHECK_EQ(mem[0xc000], 0);
    const soundsinth::chiptune::CmdSink sink{nullptr, [](void*, uint32_t, const uint8_t*, uint32_t) {}};
    s.frame(sink);
    CHECK_EQ(mem[0x10], 0x24);
    CHECK_EQ(mem[0xc000], 0x23);
    s.frame(sink);
    CHECK_EQ(mem[0xc000], 0x24);
}

// Порты чипов картриджа: ОЗУ N163 с шагом адреса, регистры VRC6 и MMC5,
// умножитель MMC5; кусок mixe - громкость N163.
void test_nsf_cart() {
    using soundsinth::chips::NesCart;
    using soundsinth::chiptune::Nsf;
    Bytes prog(0x100, 0x60);
    const uint8_t init[] = {0xa9, 0x80, 0x8d, 0x00, 0xf8,                                                       // адрес 0 с шагом
                            0xa9, 0x12, 0x8d, 0x00, 0x48, 0xa9, 0x34, 0x8d, 0x00, 0x48,                         // ОЗУ 0 и 1
                            0xa9, 0x01, 0x8d, 0x00, 0xf8, 0xad, 0x00, 0x48, 0x8d, 0x02, 0xb0,                   // чтение ОЗУ 1 - в B002
                            0xa9, 0x07, 0x8d, 0x05, 0x52, 0x8d, 0x06, 0x52, 0xad, 0x05, 0x52, 0x8d, 0x11, 0x50, // 7 * 7 - в ЦАП
                            0x60};
    std::memcpy(&prog[0], init, sizeof(init));
    Bytes nsfe = {'N', 'S', 'F', 'E'};
    auto chunk = [&nsfe](const char* id, const Bytes& body) {
        for (uint32_t i = 0; i < 4; ++i) {
            nsfe.push_back(static_cast<uint8_t>(body.size() >> (8 * i)));
        }
        nsfe.insert(nsfe.end(), id, id + 4);
        nsfe.insert(nsfe.end(), body.begin(), body.end());
    };
    chunk("INFO", {0x00, 0x80, 0x00, 0x80, 0x80, 0x80, 0, Nsf::kCart, 1, 0});
    chunk("mixe", {6, 0x4c, 0x04}); // 11 дБ
    chunk("DATA", prog);
    chunk("NEND", {});
    static uint8_t mem[Nsf::kMemBytes];
    Nsf s;
    CHECK(s.open(nsfe.data(), static_cast<uint32_t>(nsfe.size())));
    CHECK_EQ(s.n163_level(), 56);
    s.start(mem);
    uint8_t reg[NesCart::kRegs] = {};
    const soundsinth::chiptune::CmdSink sink{reg, [](void* self, uint32_t, const uint8_t* b, uint32_t) {
                                                 if (b[0] == 0x42) static_cast<uint8_t*>(self)[b[1]] = b[2];
                                             }};
    s.frame(sink);
    CHECK(reg[0] == 0x12 && reg[1] == 0x34);
    CHECK_EQ(reg[0x8e], 0x34);
    CHECK_EQ(reg[NesCart::kRegMmc5 + 0x11], 49);
}

void test_sap() {
    const Bytes m = sap_module();
    CHECK(soundsinth::chiptune::Sap::sniff(m.data(), static_cast<uint32_t>(m.size())));
    static soundsinth::chiptune::Sap s;
    std::vector<uint8_t> mem(soundsinth::chiptune::Sap::kMemBytes);
    CHECK(s.open(m.data(), static_cast<uint32_t>(m.size()), mem.data()));
    CHECK(s.stereo());
    CHECK(std::strcmp(s.name(), "t") == 0 && std::strcmp(s.author(), "a") == 0);
    CHECK_EQ(s.periods(), 99u); // 2 с * 1773447 / 35568
    Bytes seen;
    const soundsinth::chiptune::CmdSink sink{&seen, [](void* self, uint32_t, const uint8_t* bytes, uint32_t n) {
                                                 static_cast<Bytes*>(self)->insert(static_cast<Bytes*>(self)->end(), bytes, bytes + n);
                                             }};
    s.frame(sink);
    Bytes want;
    for (uint32_t chip = 0; chip < 2; ++chip) {
        for (uint32_t r = 0; r < 9; ++r) {
            const uint8_t v = chip != 0 ? 0 : r == 2 ? 0x47 : r == 4 ? 0x39 : r == 8 ? 0xa5 : 0;
            want.insert(want.end(), {0xbb, static_cast<uint8_t>(r | chip << 7), v});
        }
    }
    want.insert(want.end(), {0xbb, 0x00, 0x01, 0xbb, 0x81, 0x01});
    CHECK(seen == want);
    seen.clear();
    s.frame(sink);
    const Bytes want2 = {0xbb, 0x00, 0x02, 0xbb, 0x81, 0x02};
    CHECK(seen == want2);

    auto* mm = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mm);
    soundsinth::io::MemoryByteSource src(m.data(), static_cast<uint32_t>(m.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mm, 0, false, t, &error));
    CHECK(std::strcmp(t.format, "SAP") == 0);
    CHECK_EQ(t.frames, 99u + soundsinth::vgm::kFadeFrames / soundsinth::vgm::kRate * (1773447u / 35568u));
    CHECK_EQ(t.player->info().count, 2u);
    soundsinth::memory::track_memory_destroy(*mm);
    delete mm;
}

// SNDH: INIT заводит таймер A через Xbtimer (/4, 64: 9600 Гц), его
// обработчик переключает громкость канала A (как SID-звук) и снимает
// обслуживание в ISRA; PLAY пишет 0x55 в регистр 0 YM.
Bytes sndh_module() {
    Bytes d           = {0x60, 0x00, 0x00, 0x28, 0x4e, 0x75, 0x4e, 0x71, 0x60, 0x00, 0x00, 0x56};
    const char tags[] = "SNDHTITLt\0COMMc\0TC50\0\0##01HDNS";
    d.insert(d.end(), tags, tags + sizeof(tags) - 1);
    const uint8_t code[] = {// INIT: Xbtimer(0, 1, 64, обработчик)
                            0x48, 0x7a, 0x00, 0x1a, 0x3f, 0x3c, 0x00, 0x40, 0x3f, 0x3c, 0x00, 0x01, 0x3f, 0x3c, 0x00, 0x00, 0x3f, 0x3c, 0x00, 0x1f, 0x4e, 0x4e,
                            0x4f, 0xef, 0x00, 0x0c, 0x4e, 0x75,
                            // обработчик: eori.b #15,$7000; reg 8 = $7000; bclr #5,$fffa0f; rte
                            0x0a, 0x38, 0x00, 0x0f, 0x70, 0x00, 0x11, 0xfc, 0x00, 0x08, 0x88, 0x00, 0x11, 0xf8, 0x70, 0x00, 0x88, 0x02, 0x08, 0xb8, 0x00, 0x05,
                            0xfa, 0x0f, 0x4e, 0x73,
                            // PLAY: lea $ffff8800,a0; move.b #0,(a0); move.b #$55,2(a0); rts
                            0x41, 0xf8, 0x88, 0x00, 0x10, 0xbc, 0x00, 0x00, 0x11, 0x7c, 0x00, 0x55, 0x00, 0x02, 0x4e, 0x75};
    d.insert(d.end(), code, code + sizeof(code));
    return d;
}

// SNDH: первый период - регистры YM после INIT, запись PLAY и 192 записи
// громкости от таймера A; загрузка - метка SND, YM2149, 50 Гц.
void test_sndh() {
    const Bytes m = sndh_module();
    CHECK(soundsinth::chiptune::Sndh::sniff(m.data(), static_cast<uint32_t>(m.size())));
    static soundsinth::chiptune::Sndh s;
    const uint32_t need = soundsinth::chiptune::Sndh::ram_need(static_cast<uint32_t>(m.size()));
    std::vector<uint8_t> ram(need);
    CHECK(s.open(m.data(), static_cast<uint32_t>(m.size()), ram.data(), need));
    CHECK(std::strcmp(s.title(), "t") == 0 && std::strcmp(s.composer(), "c") == 0);
    CHECK_EQ(s.rate(), 50u);
    CHECK_EQ(s.periods(), soundsinth::chiptune::Sndh::kDefaultSecs * 50u);
    struct Seen {
        uint32_t vol = 0, tone = 0, other = 0;
    } seen;
    const soundsinth::chiptune::CmdSink sink{&seen, [](void* self, uint32_t, const uint8_t* b, uint32_t) {
                                                 auto& c = *static_cast<Seen*>(self);
                                                 (b[1] == 8 ? c.vol : b[1] == 0 && b[2] == 0x55 ? c.tone : c.other)++;
                                             }};
    s.frame(sink);
    CHECK_EQ(seen.tone, 1u);
    seen = Seen();
    s.frame(sink);
    std::printf("  sndh: timer A volume writes per 20 ms: %u (want 192)\n", seen.vol);
    CHECK(seen.vol >= 190 && seen.vol <= 194);
    CHECK_EQ(seen.other, 0u);

    auto* mm = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mm);
    soundsinth::io::MemoryByteSource src(m.data(), static_cast<uint32_t>(m.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mm, 0, false, t, &error));
    CHECK(std::strcmp(t.format, "SND") == 0);
    // YM и дежурный DMA STE: файл DMA не трогает - хосту не виден.
    CHECK_EQ(t.player->info().count, 2u);
    CHECK(t.player->info().chips[1].kind == soundsinth::vgm::Chip::SteDma && !t.player->shown(1));
    // Громкость канала таймером через одно значение - приём SID, итог за секунду.
    CHECK(t.tricks != nullptr && t.tricks->load() == 0u);
    std::vector<int32_t> l(882), r(882);
    for (uint32_t i = 0; i < 60; ++i) {
        t.player->render_add(l.data(), r.data(), 882);
    }
    CHECK_EQ(t.tricks->load(), soundsinth::chiptune::kTrickSid);
    soundsinth::memory::track_memory_destroy(*mm);
    delete mm;
}

// ASC 1.x: позиция 0, паттерн 0 в одну строку - нота 48 в канале A, B и C
// пустые. Таблица паттернов с 10, сэмплов с 19 (сэмпл 0 на 64 от неё),
// орнаментов с 86 (орнамент 0 в конце, модуль от 256 байт).
Bytes asc_module() {
    Bytes m(256, 0);
    const uint8_t head[] = {3, 0, 10, 0, 19, 0, 86, 0, 1, 0};
    const uint8_t pat[]  = {6, 0, 8, 0, 8, 0, 0x30, 0xff, 0x5d};
    const uint8_t smp[]  = {0xe0, 0, 0xf8}; // петля на себя: громкость 15, шум выключен
    std::memcpy(&m[0], head, sizeof(head));
    std::memcpy(&m[10], pat, sizeof(pat));
    m[19] = 64;
    std::memcpy(&m[83], smp, sizeof(smp));
    m[86]  = 168;
    m[254] = 0xe0;
    return m;
}

// Первый кадр, петля через 3 кадра и поиск за 200 байтами кода.
void test_asc() {
    const Bytes m = asc_module();
    CHECK_EQ(soundsinth::chiptune::Asc::sniff(m.data(), static_cast<uint32_t>(m.size())), 1);
    CHECK(!soundsinth::chiptune::Pt2::sniff(m.data(), static_cast<uint32_t>(m.size())));
    CHECK(!soundsinth::chiptune::Stc::sniff(m.data(), static_cast<uint32_t>(m.size())));
    static soundsinth::chiptune::Asc a;
    CHECK(a.open(m.data(), static_cast<uint32_t>(m.size())));
    soundsinth::chiptune::ChipRegs r;
    a.frame(r);
    CHECK_EQ(r.r[0] | r.r[1] << 8, static_cast<int>(soundsinth::chiptune::kAsm[48]));
    CHECK_EQ(r.r[7], 0x08);
    CHECK_EQ(r.r[8], 15);
    CHECK_EQ(r.r[9], 0);
    a.frame(r);
    a.frame(r);
    CHECK_EQ(a.loops(), 1u);

    auto* mem = new soundsinth::memory::TrackMemory();
    soundsinth::memory::track_memory_create(*mem);
    Bytes f(200, 0xc3);
    f.insert(f.end(), m.begin(), m.end());
    soundsinth::io::MemoryByteSource src(f.data(), static_cast<uint32_t>(f.size()));
    soundsinth::chiptune::Track t;
    const char* error = nullptr;
    CHECK(soundsinth::chiptune::load_track(src.as_byte_source(), *mem, 0, false, t, &error, nullptr, nullptr, true));
    CHECK_EQ(t.at, 200u);
    CHECK(std::strcmp(t.format, "ASC") == 0);
    CHECK_EQ(t.version, 0x100);
    soundsinth::memory::track_memory_destroy(*mem);
    delete mem;
}

// STP: адреса уже смещения (FixesCount 1); поток A с 10 - нота 48 сэмплом 0
// и 4 пустые ячейки, B и C с 17; орнамент 0 с 19, сэмпл 0 с 22, позиции с
// 28, таблицы паттернов, орнаментов и сэмплов с 140, 146, 178.
Bytes stp_module() {
    Bytes m(208, 0);
    const uint8_t head[] = {3, 28, 0, 140, 0, 146, 0, 178, 0, 1};
    const uint8_t data[] = {0x61, 0x31, 0xe0, 0xe0, 0xe0, 0xe0, 0x00, 0x84, 0xe0, 0, 1, 0, 0, 1, 0x8f, 0, 0, 0};
    const uint8_t pos[]  = {1, 0, 0, 0};
    const uint8_t pat[]  = {10, 0, 17, 0, 17, 0};
    std::memcpy(&m[0], head, sizeof(head));
    std::memcpy(&m[10], data, sizeof(data));
    std::memcpy(&m[28], pos, sizeof(pos));
    std::memcpy(&m[140], pat, sizeof(pat));
    m[146] = 19;
    m[178] = 22;
    return m;
}

void test_stp() {
    const Bytes m = stp_module();
    CHECK(soundsinth::chiptune::Stp::sniff(m.data(), static_cast<uint32_t>(m.size())));
    CHECK(!soundsinth::chiptune::Pt2::sniff(m.data(), static_cast<uint32_t>(m.size())));
    CHECK(!soundsinth::chiptune::Stc::sniff(m.data(), static_cast<uint32_t>(m.size())));
    CHECK(soundsinth::chiptune::Asc::sniff(m.data(), static_cast<uint32_t>(m.size())) < 0);
    static soundsinth::chiptune::Stp a;
    CHECK(a.open(m.data(), static_cast<uint32_t>(m.size())));
    soundsinth::chiptune::ChipRegs r;
    a.frame(r);
    CHECK_EQ(r.r[0] | r.r[1] << 8, static_cast<int>(soundsinth::chiptune::kSoundTrackerPro[48]));
    CHECK_EQ(r.r[7], 0x3e); // шум A выключен, B и C молчат с выключенными тоном и шумом
    CHECK_EQ(r.r[8], 15);
    CHECK_EQ(r.r[9], 0);
    for (uint32_t i = 1; i < 15; ++i) {
        CHECK_EQ(a.loops(), 0u);
        a.frame(r);
    }
    CHECK_EQ(a.loops(), 1u);
}

// SQT, скомпилирован с 0x6100: таблица сэмплов с 10 (сэмпл 1 - с 158),
// орнаментов нет, паттерн 1 с 32 - 11 строк: нота 48 сэмплом 1, затем
// пропуск; позиция с 18 - паттерн 1 во всех каналах, темп 3; за ней конец.
Bytes sqt_module() {
    Bytes m(256, 0);
    const uint16_t head[] = {0x0100, 0x610a, 0x610e, 0x610e, 0x6112, 0x6112, 0x619e, 0x6100, 0x6120};
    for (uint32_t i = 0; i < sizeof(head) / sizeof(head[0]); ++i) {
        m[2 * i]     = static_cast<uint8_t>(head[i]);
        m[2 * i + 1] = static_cast<uint8_t>(head[i] >> 8);
    }
    const uint8_t pos[] = {1, 0, 1, 0, 1, 0, 3};
    const uint8_t pat[] = {11, 0x30, 0x82, 0xaa};
    std::memcpy(&m[18], pos, sizeof(pos));
    std::memcpy(&m[32], pat, sizeof(pat));
    m[159] = 32; // петля на весь сэмпл
    for (uint32_t i = 0; i < 32; ++i) {
        m[160 + 3 * i] = 0x0f; // громкость 15
        m[161 + 3 * i] = 0x40; // тон включён, шум нет
    }
    return m;
}

void test_sqt() {
    const Bytes m = sqt_module();
    CHECK(soundsinth::chiptune::Sqt::sniff(m.data(), static_cast<uint32_t>(m.size())));
    CHECK(!soundsinth::chiptune::Stp::sniff(m.data(), static_cast<uint32_t>(m.size())));
    static soundsinth::chiptune::Sqt a;
    CHECK(a.open(m.data(), static_cast<uint32_t>(m.size())));
    soundsinth::chiptune::ChipRegs r;
    a.frame(r);
    for (uint32_t c = 0; c < 3; ++c) {
        CHECK_EQ(r.r[2 * c] | r.r[2 * c + 1] << 8, static_cast<int>(soundsinth::chiptune::kSqTracker[48]));
        CHECK_EQ(r.r[8 + c], 15);
    }
    CHECK_EQ(r.r[7], 0x38); // шум выключен у всех каналов
    for (uint32_t i = 1; i < 33; ++i) {
        CHECK_EQ(a.loops(), 0u);
        a.frame(r);
    }
    CHECK_EQ(a.loops(), 1u);
}

void run_chiptune_tests() {
    test_hrust1();
    test_msp();
    test_lzs();
    test_frames();
    test_hot_window();
    test_pair_and_log();
    test_search();
    test_pt2_stc();
    test_st1_st3();
    test_pt1();
    test_gtr();
    test_psm();
    test_ftc();
    test_psc();
    test_tfe();
    test_dump();
    test_mtc();
    test_ice();
    test_ym_fx();
    test_mym();
    test_lh5_corrupt();
    test_ayemul();
    test_ay_machine_by_tuning();
    test_ayemul_turbosound();
    test_ayemul_dual();
    test_kss();
    test_kss_stuck();
    test_sap();
    test_nsf();
    test_nes_cart();
    test_nsf_cart();
    test_nsf_banks();
    test_s98();
    test_sndh();
    test_asc();
    test_stp();
    test_sqt();
    test_etracker();
    test_tfd();
    test_tfc();
}
