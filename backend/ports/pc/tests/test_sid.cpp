// SPDX-License-Identifier: MIT
// SID: чип 6581/8580, машина C64 и файлы PSID, RSID.

#include "testing.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <new>
#include <utility>
#include <vector>

#include "core/chips/sid_out.h"
#include "core/chiptune/sid.h"

namespace {

using Bytes = std::vector<uint8_t>;
using soundsinth::chips::SidChip;
using soundsinth::chips::SidEnvelope;
using soundsinth::chips::SidMixes;
using soundsinth::chips::SidOut;
using soundsinth::chiptune::Sid;

constexpr uint32_t kPal = 985248;

Bytes sid_file(const char* magic, uint8_t version, uint16_t load, uint16_t init, uint16_t play, std::initializer_list<uint8_t> code) {
    Bytes f(0x7c, 0);
    std::memcpy(&f[0], magic, 4);
    const auto word = [&f](uint32_t at, uint16_t v) {
        f[at]      = static_cast<uint8_t>(v >> 8);
        f[at + 1u] = static_cast<uint8_t>(v);
    };
    word(0x04, version);
    word(0x06, 0x7c);
    word(0x0a, init);
    word(0x0c, play);
    word(0x0e, 3);
    word(0x10, 2);
    std::memcpy(&f[0x16], "Tune", 4);
    std::memcpy(&f[0x36], "Me", 2);
    word(0x76, 0x14); // PAL, 6581
    f.push_back(static_cast<uint8_t>(load));
    f.push_back(static_cast<uint8_t>(load >> 8));
    f.insert(f.end(), code);
    return f;
}

struct Log {
    std::vector<std::pair<uint8_t, uint8_t>> w;
    uint32_t count(uint8_t reg) const {
        return static_cast<uint32_t>(std::count_if(w.begin(), w.end(), [reg](const auto& x) { return x.first == reg; }));
    }
    int last(uint8_t reg) const {
        for (auto i = w.rbegin(); i != w.rend(); ++i) {
            if (i->first == reg) return i->second;
        }
        return -1;
    }
};

Log run(Sid& s, uint32_t frames) {
    Log log;
    const soundsinth::chiptune::CmdSink sink{&log,
                                             [](void* self, uint32_t, const uint8_t* b, uint32_t) { static_cast<Log*>(self)->w.emplace_back(b[1], b[2]); }};
    for (uint32_t i = 0; i < frames; ++i) {
        s.frame(sink);
    }
    return log;
}

uint8_t mem[Sid::kMemBytes];

// INIT пишет номер песни, PLAY считает вызовы и пишет во второй SID.
void test_psid() {
    Bytes f  = sid_file("PSID", 3, 0x1000, 0x1000, 0x1010,
                        {0x8d, 0x01, 0xd4, 0xa9, 0x00, 0x85, 0x02, 0x60, 0, 0, 0, 0, 0, 0, 0, 0, 0xe6, 0x02, 0xa5, 0x02, 0x8d, 0x20, 0xd4, 0x60});
    f[0x7a]  = 0x42;
    f[0x77] |= 0x80; // второй - 8580
    Sid s;
    CHECK(s.open(f.data(), static_cast<uint32_t>(f.size()), -1) == nullptr);
    CHECK_EQ(s.songs(), 3u);
    CHECK_EQ(s.song(), 1u);
    CHECK_EQ(s.rate(), 50u);
    CHECK_EQ(s.chips(), 2u);
    CHECK_EQ(s.old_chips(), 1u);
    CHECK(std::strcmp(s.title(), "Tune") == 0);
    CHECK(std::strcmp(s.author(), "Me") == 0);
    s.start(mem);
    const Log log = run(s, 10);
    CHECK_EQ(log.last(1), 1);
    CHECK(log.last(0x20) >= 9 && log.last(0x20) <= 10);

    // Обрезанные: отказ или разбор без выхода за данные.
    for (uint32_t n = 0; n < f.size(); ++n) {
        const Bytes a(f.begin(), f.begin() + n);
        s.open(a.data(), n, 0);
    }
}

// Обработчик таймера A через вектор $0314 с выходом в ПЗУ: 60 раз в секунду.
void test_rsid() {
    const Bytes f = sid_file("RSID", 2, 0x1000, 0x1000, 0, {0x78, 0xa9, 0x10, 0x8d, 0x14, 0x03, 0xa9, 0x10, 0x8d, 0x15, 0x03, 0x58, 0x60,
                                                            0,    0,    0,    0xe6, 0x02, 0xa5, 0x02, 0x8d, 0x00, 0xd4, 0x4c, 0x31, 0xea});
    Sid s;
    CHECK(s.open(f.data(), static_cast<uint32_t>(f.size()), 0) == nullptr);
    s.start(mem);
    const uint32_t hits = run(s, 100).count(0);
    CHECK(hits >= 118 && hits <= 121);

    Bytes bad  = f;
    bad[0x77] |= 2; // программа на BASIC
    CHECK(s.open(bad.data(), static_cast<uint32_t>(bad.size()), 0) != nullptr);
    bad       = f;
    bad[5]    = 5;
    bad[0x76] = 8; // FM
    CHECK(s.open(bad.data(), static_cast<uint32_t>(bad.size()), 0) != nullptr);
}

// VIC и процессор: чтение регистров, стоянка на плохих строках, KIL при
// таймере NMI.
void test_c64() {
    const auto play = [](std::initializer_list<uint8_t> code, uint32_t frames) {
        const Bytes f = sid_file("RSID", 2, 0x1000, 0x1000, 0, code);
        Sid s;
        CHECK(s.open(f.data(), static_cast<uint32_t>(f.size()), 0) == nullptr);
        s.start(mem);
        return run(s, frames);
    };
    // D020 = 5 читается F5, D015 после включения - 0 (XOR 3).
    const Log regs = play({0xa9, 0x05, 0x8d, 0x20, 0xd0, 0xad, 0x20, 0xd0, 0x8d, 0x01, 0xd4, 0xad, 0x15, 0xd0, 0x49, 0x03, 0x8d, 0x00, 0xd4, 0x60}, 1);
    CHECK_EQ(regs.last(1), 0xf5);
    CHECK_EQ(regs.last(0), 3);
    // INC $D401 и JMP - 9 тактов; в кадре 19656 тактов, 25 плохих строк по 42.
    const Log loop      = play({0x78, 0xee, 0x01, 0xd4, 0x4c, 0x01, 0x10}, 100);
    const uint32_t laps = loop.count(1);
    CHECK(laps > 206733u - 30u && laps < 206733u + 30u);
    // Таймер A CIA 2 запрашивает NMI, процессор стоит на KIL: рендер кончается.
    play({0xa9, 0x81, 0x8d, 0x0d, 0xdd, 0xa9, 0x11, 0x8d, 0x0e, 0xdd, 0x02}, 5);
}

// Нота снята на 50-м кадре: конец мелодии - её затухание, решение - после
// kQuietSecs тишины.
void test_end() {
    const Bytes f =
        sid_file("PSID", 2, 0x1000, 0x1000, 0x1014, {0xa9, 0x1d, 0x8d, 0x01, 0xd4, 0xa9, 0xf5, 0x8d, 0x06, 0xd4, 0xa9, 0x11, 0x8d, 0x04, 0xd4, 0xa9, 0x00,
                                                     0x85, 0x02, 0x60, 0xe6, 0x02, 0xa5, 0x02, 0xc9, 0x32, 0xd0, 0x05, 0xa9, 0x10, 0x8d, 0x04, 0xd4, 0x60});
    Sid s;
    CHECK(s.open(f.data(), static_cast<uint32_t>(f.size()), 0) == nullptr);
    s.start(mem);
    run(s, 48);
    CHECK_EQ(s.heard_to(), 48u);
    run(s, 100);
    CHECK(s.heard_to() >= 57 && s.heard_to() <= 63);
    CHECK(!s.over());
    run(s, Sid::kQuietSecs * s.rate());
    CHECK(s.over());
}

// Шаг огибающей - через steady и skip так же, как по такту.
void test_envelope() {
    SidEnvelope a, b;
    a.set_ad(0x11);
    a.set_sr(0x01);
    a.gate(true);
    b          = a;
    uint32_t t = 0;
    while (!a.silent() && t < 100000) {
        a.advance(1);
        ++t;
    }
    CHECK_EQ(t / 32u, 1011u); // подъём 255 и спад 756 шагов по 32 такта
    uint32_t left = t;
    while (left != 0) {
        const uint32_t n = std::min(b.steady(), left);
        if (n == 0) {
            b.advance(1);
            --left;
            continue;
        }
        b.skip(n);
        left -= n;
    }
    CHECK(b.silent());
}

std::vector<int32_t> tone(SidChip::Model model, uint8_t ctrl, uint32_t batch, bool slots = true, uint8_t source = 0x20) {
    static SidChip chip;
    static SidChip::Curves curves;
    static SidOut out;
    alignas(8) static uint8_t memory[SidMixes::bytes(1)];
    auto* const mixes = new (memory) SidMixes(slots ? sizeof(memory) : 0);
    out.init(kPal, 44100, 1);
    chip.init(kPal, model, {&out.bus(), 1, 1.0f}, &curves, mixes);
    chip.write(0x18, 0x1f);
    chip.write(0x15, 7);
    chip.write(0x16, 0x60);
    chip.write(0x17, 0x82);
    for (uint32_t v = 0; v < 3; ++v) {
        const auto r = static_cast<uint8_t>(v * 7u);
        chip.write(r + 1u, static_cast<uint8_t>(0x1d - 5u * v));
        chip.write(r + 3u, 8);
        chip.write(r + 6u, 0xf0);
        chip.write(r + 4u, static_cast<uint8_t>(v == 0 ? ctrl | 1u : v == 2 ? source : 0x20u));
    }
    std::vector<int32_t> l(8820), r(8820);
    for (uint32_t i = 0; i < l.size(); i += batch) {
        out.render(&chip, 1, &l[i], &r[i], std::min<uint32_t>(batch, static_cast<uint32_t>(l.size()) - i), 1);
    }
    CHECK_EQ(r[5000], l[5000]);
    return l;
}

// Таблицу, взятую другим чипом на такт позже, отстающий чип не отбирает.
void test_mixes() {
    alignas(8) static uint8_t memory[SidMixes::bytes(1)];
    auto* const mixes               = new (memory) SidMixes(sizeof(memory));
    static const int16_t dac[2][64] = {};
    CHECK(mixes->find(0x30, true, 100000, dac) != nullptr);
    CHECK(mixes->find(0x60, true, 99990, dac) == nullptr);
    CHECK(mixes->find(0x60, true, 130000, dac) != nullptr);
}

// Все сочетания волн: звук не зависит от дробления счёта, частота пилы -
// по регистру.
void test_chip() {
    for (const auto model : {SidChip::Model::Mos6581, SidChip::Model::Mos8580}) {
        for (uint32_t ctrl = 0x10; ctrl < 0x100; ctrl += 0x10) {
            for (const uint32_t mod : {0u, 2u, 4u, 6u}) {
                const auto c = static_cast<uint8_t>(ctrl | mod);
                const auto a = tone(model, c, 441), b = tone(model, c, 1, false);
                int32_t worst = 0;
                for (uint32_t i = 0; i < a.size(); ++i) {
                    worst = std::max(worst, std::abs(a[i] - b[i]));
                }
                CHECK(worst <= 24);
            }
        }
        // Источник с сочетанием волн ведёт первый голос: у 6581 волна
        // прижимает его фазу.
        for (const uint8_t source : {0x31, 0x51, 0x61, 0x71, 0xa1}) {
            for (const uint8_t c : {0x42, 0x14, 0x16, 0x22}) {
                const auto a = tone(model, c, 441, true, source), b = tone(model, c, 1, false, source);
                int32_t worst = 0;
                for (uint32_t i = 0; i < a.size(); ++i) {
                    worst = std::max(worst, std::abs(a[i] - b[i]));
                }
                CHECK(worst <= 24);
            }
        }
        const auto saw    = tone(model, 0x20, 64);
        uint32_t crossing = 0;
        for (uint32_t i = 4411; i < saw.size(); ++i) {
            crossing += saw[i - 1u] < 0 && saw[i] >= 0 ? 1u : 0u;
        }
        CHECK(crossing >= 43 && crossing <= 45); // 0x1d00: 436 Гц за 0.1 с
    }
}

} // namespace

void run_sid_tests() {
    test_psid();
    test_rsid();
    test_c64();
    test_end();
    test_envelope();
    test_mixes();
    test_chip();
}
