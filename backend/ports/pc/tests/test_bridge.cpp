// SPDX-License-Identifier: MIT
// Протокол моста ESP32-C3: кадры, каналы, пределы потоков, перезапуск сторон.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

#include "net/bridge/frame.h"
#include "net/bridge/mux.h"

#include "testing.h"

namespace {

using namespace net::bridge;
using Bytes = std::vector<uint8_t>;

uint32_t g_seed = 1;
uint32_t rnd(uint32_t n) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return (g_seed >> 8) % n;
}

Bytes wire_frame(uint8_t channel, uint8_t number, const Bytes& data) {
    uint8_t raw[kFrameRaw] = {channel, number};
    std::memcpy(raw + 2, data.data(), data.size());
    uint8_t out[kFrameWire];
    const uint32_t n = encode_frame(raw, static_cast<uint32_t>(data.size()), out);
    CHECK(n <= kFrameWire);
    return Bytes(out, out + n);
}

std::vector<Bytes> read_all(FrameReader& r, const Bytes& wire) {
    std::vector<Bytes> got;
    for (uint32_t at = 0, used = 0; at < wire.size(); at += used) {
        Frame f;
        const uint32_t n    = 1u + rnd(90);
        const uint32_t left = static_cast<uint32_t>(wire.size()) - at;
        if (r.feed(&wire[at], n < left ? n : left, used, f)) got.emplace_back(f.data, f.data + f.bytes);
    }
    return got;
}

void test_frames() {
    CHECK_EQ(crc16(reinterpret_cast<const uint8_t*>("123456789"), 9), 0x29b1);
    bool same = true, one_zero = true;
    FrameReader r;
    for (uint32_t kind = 0; kind < 3; ++kind) {
        for (uint32_t n = 0; n <= kFrameData; ++n) {
            Bytes data(n);
            for (uint8_t& b : data) {
                b = static_cast<uint8_t>(kind == 0 ? 0u : kind == 1 ? 1u + rnd(255) : rnd(4) == 0 ? 0u : rnd(256));
            }
            const Bytes wire = wire_frame(5, static_cast<uint8_t>(n), data);
            for (uint32_t i = 0; i + 1u < wire.size(); ++i) {
                one_zero &= wire[i] != 0;
            }
            const auto got  = read_all(r, wire);
            same           &= got.size() == 1 && got[0] == data;
        }
    }
    CHECK(same);
    CHECK(one_zero);
    CHECK_EQ(r.damaged(), 0u);
}

// Текст загрузчика перед кадром, порча байта, кадр длиннее предела.
void test_frame_damage() {
    const Bytes data = {1, 0, 2, 3};
    FrameReader r;
    Bytes wire;
    for (const char* s = "ESP-ROM:esp32c3-api1\r\nrst:0x15"; *s != 0; ++s) {
        wire.push_back(static_cast<uint8_t>(*s));
    }
    const Bytes good = wire_frame(1, 7, data);
    wire.insert(wire.end(), good.begin(), good.end()); // пропал вместе с текстом
    wire.insert(wire.end(), good.begin(), good.end());
    CHECK_EQ(read_all(r, wire).size(), 1u);
    CHECK_EQ(r.damaged(), 1u);

    uint32_t passed = 0;
    for (uint32_t i = 0; i < good.size(); ++i) {
        for (uint32_t bit = 0; bit < 8; ++bit) {
            FrameReader q;
            Bytes bad = good;
            bad[i]    = static_cast<uint8_t>(bad[i] ^ 1u << bit);
            bad.insert(bad.end(), good.begin(), good.end());
            for (const Bytes& b : read_all(q, bad)) {
                passed += b != data;
            }
        }
    }
    CHECK_EQ(passed, 0u);

    Bytes flood(3000, 0x55);
    flood.push_back(0);
    flood.insert(flood.end(), good.begin(), good.end());
    FrameReader q;
    CHECK_EQ(read_all(q, flood).size(), 1u);
}

// Сторона моста: в каждом потоке - счётчик, приёмник сверяет его подряд.
struct Side {
    Mux mux;
    uint32_t out_at[kChannels] = {}, in_at[kChannels] = {};
    uint32_t out_end[kChannels] = {};
    uint32_t held[kChannels]    = {}; // принято и не прочитано программой
    uint32_t most               = 0;
    std::deque<Bytes> hid;
    std::vector<Bytes> hid_got;
    uint32_t ups = 0, downs = 0, pong = 0;
    bool torn                         = false; // чужой байт в потоке
    static constexpr uint32_t kBuffer = 2048;

    struct Tap {
        Side* side;
        uint32_t channel;
    } taps[kChannels];

    static uint8_t value(uint32_t channel, uint32_t at) { return static_cast<uint8_t>(at * 7u + (at >> 8) + channel * 31u); }

    void start(uint32_t nonce) {
        mux.start(nonce, {this,
                          [](void* self, bool up) {
                              auto& s = *static_cast<Side*>(self);
                              ++(up ? s.ups : s.downs);
                              if (up) return;
                              for (uint32_t c = 0; c < kChannels; ++c) {
                                  s.out_at[c] = s.in_at[c] = s.held[c] = 0;
                              }
                          },
                          [](void* self, uint32_t token) { static_cast<Side*>(self)->pong = token; }});
        for (uint32_t c = static_cast<uint32_t>(Channel::At); c < kChannels; ++c) {
            taps[c] = {this, c};
            mux.attach(static_cast<Channel>(c), {&taps[c],
                                                 [](void* self, uint8_t* out, uint32_t cap) {
                                                     auto& t    = *static_cast<Tap*>(self);
                                                     Side& s    = *t.side;
                                                     uint32_t n = s.out_end[t.channel] - s.out_at[t.channel];
                                                     if (n > cap) n = cap;
                                                     for (uint32_t i = 0; i < n; ++i) {
                                                         out[i] = value(t.channel, s.out_at[t.channel]++);
                                                     }
                                                     return n;
                                                 },
                                                 [](void* self, const uint8_t* data, uint32_t n) {
                                                     auto& t = *static_cast<Tap*>(self);
                                                     Side& s = *t.side;
                                                     for (uint32_t i = 0; i < n; ++i) {
                                                         s.torn |= data[i] != value(t.channel, s.in_at[t.channel]++);
                                                     }
                                                     s.held[t.channel] += n;
                                                     if (s.held[t.channel] > s.most) s.most = s.held[t.channel];
                                                 },
                                                 [](void* self) {
                                                     auto& t = *static_cast<Tap*>(self);
                                                     return kBuffer - t.side->held[t.channel];
                                                 }});
        }
        mux.attach(Channel::Hid,
                   {this,
                    [](void* self, uint8_t* out, uint32_t) {
                        auto& s = *static_cast<Side*>(self);
                        if (s.hid.empty()) return 0u;
                        const Bytes b = s.hid.front();
                        s.hid.pop_front();
                        std::memcpy(out, b.data(), b.size());
                        return static_cast<uint32_t>(b.size());
                    },
                    [](void* self, const uint8_t* data, uint32_t n) { static_cast<Side*>(self)->hid_got.emplace_back(data, data + n); }, nullptr});
    }
    void read(uint32_t channel, uint32_t n) { held[channel] -= n < held[channel] ? n : held[channel]; }
};

struct Cable {
    Side a, b;
    Bytes ab, ba;
    uint32_t now = 0, frames = 0;

    void carry(Bytes& pipe, Side& to) {
        uint32_t n = 1u + rnd(700);
        if (n > pipe.size()) n = static_cast<uint32_t>(pipe.size());
        if (n == 0) return;
        to.mux.receive(pipe.data(), n);
        pipe.erase(pipe.begin(), pipe.begin() + n);
    }
    void load(Side& from, Bytes& pipe) {
        uint8_t out[kFrameWire];
        while (pipe.size() < 2u * kFrameWire) {
            const uint32_t n = from.mux.send(out, now);
            if (n == 0) break;
            ++frames;
            pipe.insert(pipe.end(), out, out + n);
        }
    }
    void step() {
        now += 1000;
        load(a, ab);
        load(b, ba);
        carry(ab, b);
        carry(ba, a);
    }
    void steps(uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) {
            step();
        }
    }
};

constexpr uint32_t kAt = static_cast<uint32_t>(Channel::At), kNet0 = static_cast<uint32_t>(Channel::Net0);

// Потоки в обе стороны; программа, которая не читает AT, сеть не держит.
void test_streams() {
    static Cable c;
    c = Cable();
    c.a.start(11);
    c.b.start(22);
    c.steps(20);
    CHECK(c.a.mux.up() && c.b.mux.up());
    CHECK(c.a.ups == 1 && c.b.ups == 1);
    c.a.out_end[kAt]       = 100000;
    c.b.out_end[kAt]       = 50000;
    c.b.out_end[kNet0]     = 400000;
    c.b.out_end[kNet0 + 1] = 400000;
    for (uint32_t i = 0; i < 1000; ++i) {
        c.step();
        c.a.read(kNet0, 2000);
        c.a.read(kNet0 + 1, 2000);
        c.b.read(kAt, 1000);
    }
    CHECK_EQ(c.a.in_at[kAt], Side::kBuffer); // не читали: буфер полон, не больше
    CHECK(c.a.in_at[kNet0] > 100000 && c.a.in_at[kNet0 + 1] > 100000);
    const uint32_t apart = c.a.in_at[kNet0] - c.a.in_at[kNet0 + 1];
    CHECK(apart + 4096u < 8192u);
    for (uint32_t i = 0; i < 8000; ++i) {
        c.step();
        for (uint32_t ch = kAt; ch < kChannels; ++ch) {
            c.a.read(ch, 1u + rnd(200)); // медленнее порта и не кратно кадру
            c.b.read(ch, 1u + rnd(200));
        }
    }
    CHECK_EQ(c.b.in_at[kAt], 100000u);
    CHECK_EQ(c.a.in_at[kAt], 50000u);
    CHECK_EQ(c.a.in_at[kNet0], 400000u);
    CHECK_EQ(c.a.in_at[kNet0 + 1], 400000u);
    CHECK(!c.a.torn && !c.b.torn);
    CHECK(c.a.most <= Side::kBuffer && c.b.most <= Side::kBuffer);
    CHECK(c.a.mux.restarts() == 0 && c.b.mux.restarts() == 0);
    c.a.mux.ping(0x12345678);
    c.steps(20);
    CHECK_EQ(c.a.pong, 0x12345678u);
}

// Программа читает по байту: кадры остаются большими.
void test_slow_reader() {
    static Cable c;
    c = Cable();
    c.a.start(1);
    c.b.start(2);
    c.steps(20);
    c.b.out_end[kAt]      = 20000;
    const uint32_t before = c.frames;
    for (uint32_t i = 0; i < 20000; ++i) {
        c.step();
        c.a.read(kAt, 1);
    }
    CHECK(c.a.in_at[kAt] >= 20000u - 1u);
    CHECK(c.frames - before < 120);
}

// Отчёт HID обгоняет закачку: перед ним только уже отданные кадры.
void test_hid_first() {
    static Cable c;
    c = Cable();
    c.a.start(1);
    c.b.start(2);
    c.steps(20);
    c.b.out_end[kNet0]  = 1u << 30;
    uint32_t ahead_most = 0;
    for (uint32_t i = 0; i < 300; ++i) {
        c.step();
        c.a.read(kNet0, 5000);
        const uint32_t ahead = static_cast<uint32_t>(c.ba.size());
        c.b.hid.push_back({static_cast<uint8_t>(i), 1, 2, 3});
        uint8_t out[kFrameWire];
        const uint32_t n = c.b.mux.send(out, c.now);
        CHECK(n != 0 && n < 20); // отчёт или предел потока, не закачка
        c.ba.insert(c.ba.end(), out, out + n);
        if (ahead > ahead_most) ahead_most = ahead;
        while (!c.b.hid.empty()) {
            c.load(c.b, c.ba);
        }
    }
    CHECK(ahead_most <= 3u * kFrameWire);
    c.steps(50);
    CHECK_EQ(c.a.hid_got.size(), 300u);
    bool order = true;
    for (uint32_t i = 0; i < c.a.hid_got.size(); ++i) {
        order &= c.a.hid_got[i][0] == static_cast<uint8_t>(i);
    }
    CHECK(order);
}

// Перезапуск стороны посреди кадра и пропажа байт: сеанс заново, потоки с
// нуля и без чужих байтов.
void test_restart() {
    static Cable c;
    c = Cable();
    c.a.start(100);
    c.b.start(200);
    c.steps(20);
    for (uint32_t round = 0; round < 40; ++round) {
        c.a.out_end[kNet0] = c.b.out_end[kNet0] = 60000;
        for (uint32_t i = 0; i < 3u + rnd(5) || c.ab.size() <= 40; ++i) {
            c.step();
            c.a.read(kNet0, 4000);
            c.b.read(kNet0, 4000);
        }
        if (round % 3 == 0) {
            // Модуль перезапущен: недосланный кадр и текст загрузчика.
            const uint32_t n = static_cast<uint32_t>(c.ba.size());
            c.ba.resize(n - rnd(n + 1u));
            for (const char* s = "ESP-ROM:esp32c3\r\n"; *s != 0; ++s) {
                c.ba.push_back(static_cast<uint8_t>(*s));
            }
            c.b = Side();
            c.b.start(300 + round);
        } else if (round % 3 == 1) {
            c.ab.erase(c.ab.begin() + 20, c.ab.begin() + 21 + rnd(20));
        } else {
            // Целый кадр: суммы сходятся, пропуск виден только по номеру.
            while (std::count(c.ab.begin(), c.ab.end(), uint8_t{0}) < 2) {
                c.now += 1000;
                uint8_t out[kFrameWire];
                const uint32_t n = c.a.mux.send(out, c.now);
                c.ab.insert(c.ab.end(), out, out + n);
                if (n == 0) c.step();
            }
            const auto first = std::find(c.ab.begin(), c.ab.end(), uint8_t{0}) + 1;
            c.ab.erase(first, std::find(first, c.ab.end(), uint8_t{0}) + 1);
        }
        c.a.out_end[kNet0] = c.b.out_end[kNet0] = 30000;
        for (uint32_t i = 0; i < 400; ++i) {
            c.step();
            c.a.read(kNet0, 4000);
            c.b.read(kNet0, 4000);
        }
        CHECK(c.a.mux.up() && c.b.mux.up());
        CHECK(c.a.in_at[kNet0] == 30000 && c.b.in_at[kNet0] == 30000);
        CHECK(!c.a.torn && !c.b.torn);
        CHECK_EQ(c.a.downs, round + 1u);
    }
}

// Другая версия протокола: сеанса нет, версия известна.
void test_foreign_version() {
    static Side s;
    s = Side();
    s.start(5);
    const Bytes hello = wire_frame(0, 0, {1, kProtocol + 1, 9, 0, 0, 0, 5, 0, 0, 0});
    s.mux.receive(hello.data(), static_cast<uint32_t>(hello.size()));
    CHECK(!s.mux.up());
    CHECK_EQ(s.mux.foreign(), kProtocol + 1);
}

} // namespace

void run_bridge_tests() {
    test_frames();
    test_frame_damage();
    test_streams();
    test_slow_reader();
    test_hid_first();
    test_restart();
    test_foreign_version();
}
