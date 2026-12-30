// SPDX-License-Identifier: MIT
// Адаптер Bluetooth: запуск, сборка событий из пакетов, поиск, молчащий адаптер.
#include <cstdint>
#include <cstring>
#include <vector>

#include "net/bt/hci.h"

#include "testing.h"

namespace {

using namespace net::bt;
using Bytes = std::vector<uint8_t>;

struct Fake {
    Hci hci;
    std::vector<Bytes> sent;
    uint32_t now     = 0;
    bool busy        = false;
    int ready        = -1;
    uint16_t dead    = 0;
    uint32_t refused = 0, ended = 0;
    std::vector<uint32_t> done; // команда << 8 | состояние

    void start() {
        HciPort p;
        p.self    = this;
        p.command = [](void* s, const uint8_t* d, uint32_t n) {
            Fake& f = *static_cast<Fake*>(s);
            if (!f.busy) f.sent.emplace_back(d, d + n);
            return !f.busy;
        };
        p.ready = [](void* s, bool ok, uint16_t op) {
            static_cast<Fake*>(s)->ready = ok;
            static_cast<Fake*>(s)->dead  = op;
        };
        p.refused    = [](void* s, uint16_t, uint8_t) { ++static_cast<Fake*>(s)->refused; };
        p.search_end = [](void* s) { ++static_cast<Fake*>(s)->ended; };
        p.done       = [](void* s, uint16_t op, uint8_t status, const uint8_t*, uint32_t) {
            static_cast<Fake*>(s)->done.push_back(static_cast<uint32_t>(op) << 8 | status);
        };
        p.event = [](void*, uint8_t, const uint8_t*, uint32_t) {};
        hci.start(p, now);
    }
    void pass(uint32_t us) {
        now += us;
        hci.step(now);
    }
    void event(uint8_t code, const Bytes& body, uint32_t packet = 16) {
        Bytes e = {code, static_cast<uint8_t>(body.size())};
        e.insert(e.end(), body.begin(), body.end());
        for (uint32_t at = 0; at < e.size(); at += packet) {
            const uint32_t left = static_cast<uint32_t>(e.size()) - at;
            hci.packet(&e[at], left < packet ? left : packet, packet);
        }
    }
    uint16_t opcode() const { return static_cast<uint16_t>(sent.back()[0] | sent.back()[1] << 8); }
    void complete(const Bytes& data, uint8_t status = 0) {
        Bytes b = {1, sent.back()[0], sent.back()[1], status};
        b.insert(b.end(), data.begin(), data.end());
        event(0x0e, b);
    }
    // Запуск до конца; features4 - байт 4 возможностей.
    void bring_up(uint8_t features4) {
        start();
        for (uint32_t i = 0; i < 20 && ready < 0; ++i) {
            pass(1000);
            if (ready >= 0) break;
            switch (opcode()) {
                case 0x1001:
                    complete({12, 0x01, 0x02, 12, 0xe7, 0x08, 0x34, 0x12});
                    break;
                case 0x1003:
                    complete({0xff, 0xff, 0xff, 0xff, features4, 0xff, 0xff, 0xff});
                    break;
                case 0x1009:
                    complete({1, 2, 3, 4, 5, 6});
                    break;
                case 0x1005:
                    complete({0xfd, 0x03, 0x40, 4, 0, 1, 0});
                    break;
                case 0x2002:
                    complete({0xfb, 0x00, 8});
                    break;
                default:
                    complete({});
                    break;
            }
        }
    }
};

void test_start() {
    Fake f;
    f.bring_up(0x40);
    CHECK_EQ(f.ready, 1);
    CHECK_EQ(f.sent.size(), 12u);
    const AdapterInfo& i = f.hci.info();
    CHECK(i.classic && i.le);
    CHECK_EQ(i.company, 0x08e7);
    CHECK_EQ(i.hci_version, 12);
    CHECK_EQ(i.lmp_subversion, 0x1234);
    CHECK_EQ(i.acl_bytes, 1021);
    CHECK_EQ(i.acl_packets, 4);
    CHECK_EQ(i.le_bytes, 251);
    CHECK_EQ(i.le_packets, 8);
    CHECK_EQ(i.addr[5], 6);
    CHECK_EQ(f.refused, 0u);

    Fake only_le;
    only_le.bring_up(0x60);
    CHECK(!only_le.hci.info().classic && only_le.hci.info().le);
    CHECK_EQ(only_le.sent.size(), 8u);

    Fake only_classic;
    only_classic.bring_up(0x00);
    CHECK(only_classic.hci.info().classic && !only_classic.hci.info().le);
    CHECK_EQ(only_classic.sent.size(), 10u);
}

void test_silent() {
    Fake f;
    f.start();
    f.busy = true;
    f.pass(1000);
    CHECK_EQ(f.sent.size(), 0u);
    f.busy = false;
    for (uint32_t i = 0; i < 100; ++i) {
        f.pass(100000);
    }
    CHECK_EQ(f.sent.size(), 3u);
    CHECK_EQ(f.ready, 0);
    CHECK_EQ(f.dead, 0x0c03);
    CHECK(!f.hci.search());
}

// Без событий адаптер проверяется командой: ответил - живёт, трижды
// промолчал - не отвечает. Есть события - не проверяется.
void test_alive() {
    Fake f;
    f.bring_up(0x40);
    const size_t start = f.sent.size();
    f.pass(4900000);
    f.event(0x3e, {0x0a, 0});
    f.pass(4900000);
    f.pass(1);
    CHECK_EQ(f.sent.size(), start);
    f.pass(200000);
    CHECK_EQ(f.sent.size(), start + 1u);
    CHECK_EQ(f.opcode(), 0x1005);
    f.complete({0xfd, 0x03, 0x40, 4, 0, 1, 0});
    f.pass(4900000);
    CHECK_EQ(f.sent.size(), start + 1u);
    for (uint32_t i = 0; i < 80; ++i) {
        f.pass(100000);
    }
    CHECK_EQ(f.sent.size(), start + 4u);
    CHECK_EQ(f.ready, 0);
    CHECK_EQ(f.dead, 0x1005);
}

// Без одной необязательной команды запуск доходит до конца, молчание на две
// подряд - адаптер завис.
void test_silent_optional() {
    for (const uint32_t mute : {1u, 2u}) {
        Fake f;
        f.start();
        for (uint32_t i = 0; i < 400 && f.ready < 0; ++i) {
            const size_t was = f.sent.size();
            f.pass(100000);
            if (f.sent.size() == was) continue;
            const uint16_t op = f.opcode();
            if (op == 0x0c45 || (mute == 2u && op == 0x0c56)) continue;
            f.complete(op == 0x1003 ? Bytes{0xff, 0xff, 0xff, 0xff, 0x40, 0xff, 0xff, 0xff} : Bytes(8, 1));
        }
        CHECK_EQ(f.ready, mute == 1u ? 1 : 0);
        CHECK_EQ(f.dead, mute == 1u ? 0 : 0x0c56);
        CHECK_EQ(f.refused, 1u);
    }
}

// Лишний байт за событием, оборванное событие, отказ на команду.
void test_events() {
    Fake f;
    f.start();
    f.pass(1);
    const uint8_t cut[] = {0x0e, 30, 1, 3, 0x0c};
    f.hci.packet(cut, sizeof(cut), 16);
    CHECK_EQ(f.hci.broken(), 1u);
    const uint8_t extra[] = {0x0e, 4, 1, 3, 0x0c, 0, 0xaa};
    f.hci.packet(extra, sizeof(extra), 16);
    CHECK_EQ(f.hci.surplus(), 1u);
    f.hci.packet(extra + 6, 1, 16);
    CHECK_EQ(f.hci.surplus(), 2u);
    f.pass(1);
    CHECK_EQ(f.opcode(), 0x1001);
    f.complete({}, 0x01);
    CHECK_EQ(f.refused, 1u);
    f.pass(1);
    CHECK_EQ(f.opcode(), 0x1003);
}

Bytes field(uint8_t type, const char* text) {
    Bytes b = {static_cast<uint8_t>(std::strlen(text) + 1u), type};
    b.insert(b.end(), text, text + std::strlen(text));
    return b;
}

void test_search() {
    Fake f;
    f.bring_up(0x40);
    CHECK(f.hci.search());
    CHECK(!f.hci.search());
    f.pass(1);
    CHECK_EQ(f.opcode(), 0x0401);
    f.event(0x0f, {0, 1, 0x01, 0x04});
    // Геймпад Classic с именем: событие 255 байт несколькими пакетами.
    Bytes eir        = {1, 9, 8, 7, 6, 5, 4, 1, 0, 0x08, 0x25, 0x00, 0x11, 0x22, 0xc4};
    const Bytes name = field(0x09, "Wireless Controller");
    eir.insert(eir.end(), name.begin(), name.end());
    eir.resize(255);
    f.event(0x2f, eir);
    f.event(0x2f, eir);
    // Клавиатура ответом с уровнем, мышь - без уровня.
    f.event(0x22, {1, 1, 1, 1, 1, 1, 1, 1, 0, 0x40, 0x25, 0x00, 0, 0, 0xd8});
    f.event(0x02, {1, 2, 2, 2, 2, 2, 2, 1, 0, 0, 0x80, 0x25, 0x00, 0, 0});
    CHECK_EQ(f.hci.devices(), 3u);
    CHECK(f.hci.device(0).kind == DeviceKind::Gamepad);
    CHECK_EQ(f.hci.device(0).rssi, -60);
    CHECK(std::strcmp(f.hci.device(0).name, "Wireless Controller") == 0);
    CHECK(f.hci.device(1).kind == DeviceKind::Keyboard);
    CHECK_EQ(f.hci.device(1).rssi, -40);
    CHECK(f.hci.device(2).kind == DeviceKind::Mouse);

    f.pass(1000000);
    CHECK_EQ(f.opcode(), 0x0401);
    f.event(0x01, {0});
    // Клавиатура и мышь имени не прислали: адаптер на запросы отвечает отказом.
    for (uint32_t i = 0; i < 2; ++i) {
        f.pass(1);
        CHECK_EQ(f.opcode(), 0x0419);
        f.event(0x0f, {0x0c, 1, 0x19, 0x04});
    }
    f.pass(1);
    CHECK_EQ(f.opcode(), 0x200b);
    f.complete({});
    f.pass(1);
    f.complete({});
    // Реклама: служба HID; ответ на запрос имени - отдельным отчётом.
    f.event(0x3e, {2, 1, 0, 1, 3, 3, 3, 3, 3, 0xc3, 4, 3, 3, 0x12, 0x18, 0xce});
    CHECK(f.hci.device(3).le && f.hci.device(3).kind == DeviceKind::Hid);
    CHECK_EQ(f.hci.device(3).addr_type, 1);
    Bytes scan      = {2, 1, 4, 1, 3, 3, 3, 3, 3, 0xc3, 9};
    const Bytes kbd = field(0x08, "Keys");
    scan.insert(scan.end(), kbd.begin(), kbd.end());
    for (const uint8_t b : {3, 0x19, 0xc1}) {
        scan.push_back(static_cast<uint8_t>(b));
    }
    scan.push_back(0xd0); // поле вида обрезано: длиннее остатка
    f.event(0x3e, scan);
    CHECK(std::strcmp(f.hci.device(3).name, "Keys") == 0);
    CHECK(f.hci.device(3).kind == DeviceKind::Hid);
    CHECK_EQ(f.hci.devices(), 4u);

    f.pass(4000000);
    CHECK_EQ(f.sent.back()[3], 1);
    f.pass(1100000);
    f.pass(1);
    CHECK_EQ(f.opcode(), 0x200c);
    CHECK_EQ(f.sent.back()[3], 0);
    f.complete({});
    // Второй круг: имена уже спрошены.
    f.pass(1);
    f.pass(1);
    CHECK_EQ(f.opcode(), 0x0401);
    CHECK_EQ(f.ended, 0u);
}

// Полный список: клавиатура вытесняет самое слабое из прочих; после остановки
// поиска номера не меняются.
void test_crowd() {
    Fake f;
    f.bring_up(0x40);
    CHECK(f.hci.search());
    f.pass(1);
    f.event(0x0f, {0, 1, 0x01, 0x04});
    const auto seen = [&f](uint8_t id, uint8_t major, uint8_t rssi) { f.event(0x22, {1, id, 1, 1, 1, 1, 1, 1, 0, 0x40, major, 0x00, 0, 0, rssi}); };
    for (uint8_t i = 0; i < Hci::kMaxDevices; ++i) {
        seen(i, 0x01, static_cast<uint8_t>(i == 7 ? 0xa0 : 0xc0));
    }
    seen(100, 0x25, 0xb0);
    CHECK_EQ(f.hci.devices(), static_cast<uint32_t>(Hci::kMaxDevices));
    CHECK(f.hci.device(7).kind == DeviceKind::Keyboard && f.hci.device(7).addr[0] == 100);
    f.hci.stop_search();
    seen(101, 0x25, 0xd0);
    for (uint32_t i = 0; i < f.hci.devices(); ++i) {
        CHECK(f.hci.device(i).addr[0] != 101);
    }
}

// Имена: клавиатура и мышь спрошены по разу, ответ, отказ и молчание.
void test_names() {
    Fake f;
    f.bring_up(0x00);
    CHECK(f.hci.search());
    f.pass(1);
    f.event(0x0f, {0, 1, 0x01, 0x04});
    f.event(0x22, {1, 1, 1, 1, 1, 1, 1, 2, 0, 0x40, 0x25, 0x00, 0x34, 0x12, 0xd8});
    f.event(0x22, {1, 2, 2, 2, 2, 2, 2, 1, 0, 0x80, 0x25, 0x00, 0, 0, 0xd8});
    f.event(0x22, {1, 3, 3, 3, 3, 3, 3, 1, 0, 0x04, 0x01, 0x00, 0, 0, 0xd8}); // компьютер
    f.pass(1000);
    CHECK_EQ(f.opcode(), 0x0401); // пока идёт поиск - не спрашивает
    f.event(0x01, {0});
    f.pass(1);
    CHECK_EQ(f.opcode(), 0x0419);
    const Bytes ask = {0x19, 0x04, 10, 1, 1, 1, 1, 1, 1, 2, 0, 0x34, 0x92};
    CHECK(f.sent.back() == ask);
    f.event(0x0f, {0, 1, 0x19, 0x04});
    Bytes name = {0, 1, 1, 1, 1, 1, 1, 'K', '1', 0};
    name.resize(255);
    f.event(0x07, name);
    CHECK(std::strcmp(f.hci.device(0).name, "K1") == 0);
    f.pass(1);
    CHECK_EQ(f.sent.back()[3], 2);
    f.event(0x0f, {0x0c, 1, 0x19, 0x04});
    f.pass(1);
    f.pass(1);
    CHECK_EQ(f.opcode(), 0x0401); // второй круг: больше спрашивать некого
    f.event(0x0f, {0, 1, 0x01, 0x04});
    f.event(0x01, {0});
    f.pass(1);
    CHECK_EQ(f.ended, 1u);
    CHECK_EQ(f.hci.devices(), 3u);
}

// Остановка: начатое снимается командой адаптеру, лишних команд нет.
void test_stop() {
    Fake f;
    f.bring_up(0x40);
    CHECK(f.hci.search());
    f.pass(1);
    f.event(0x0f, {0, 1, 0x01, 0x04});
    f.hci.stop_search();
    f.pass(1);
    f.pass(1);
    CHECK_EQ(f.opcode(), 0x0402);
    f.complete({});
    f.pass(1);
    CHECK_EQ(f.ended, 1u);

    CHECK(f.hci.search());
    f.pass(1);
    f.event(0x0f, {0, 1, 0x01, 0x04});
    f.event(0x01, {0});
    f.pass(1);
    f.complete({});
    f.pass(1);
    f.complete({});
    f.hci.stop_search();
    f.pass(1);
    f.pass(1);
    CHECK_EQ(f.opcode(), 0x200c);
    CHECK_EQ(f.sent.back()[3], 0);
    f.complete({}, 0x0c); // отказ конца поиска не задерживает
    f.pass(1);
    CHECK_EQ(f.ended, 2u);
    CHECK(f.hci.ready() && !f.hci.searching());
}

// Очередь команд: по одной, ответ - по команде, молчание - по сроку.
void test_queue() {
    Fake f;
    CHECK(!f.hci.queue(0x0406));
    f.bring_up(0x40);
    const size_t base = f.sent.size();
    const uint8_t d[] = {1, 2};
    for (uint32_t i = 0; i < 16; ++i) {
        CHECK(f.hci.queue(static_cast<uint16_t>(0x0406 + i), d, 2));
    }
    CHECK(!f.hci.queue(0x0406));
    f.pass(1);
    f.pass(1);
    CHECK_EQ(f.sent.size(), base + 1u);
    CHECK(f.sent.back() == (Bytes{6, 4, 2, 1, 2}));
    f.event(0x0f, {0, 1, 0x06, 0x04});
    f.pass(1);
    CHECK_EQ(f.opcode(), 0x0407);
    f.pass(3000000);
    CHECK_EQ(f.opcode(), 0x0408);
    CHECK(f.done == (std::vector<uint32_t>{0x040600, 0x0407ff}));
}

// Случайные пакеты: разбор не выходит за событие (под ASan и без него).
void test_garbage() {
    Fake f;
    f.bring_up(0x40);
    f.hci.search();
    f.pass(1);
    uint32_t seed     = 7;
    const auto next   = [&] { return static_cast<uint8_t>((seed = seed * 1664525u + 1013904223u) >> 24); };
    const uint8_t k[] = {0x02, 0x22, 0x2f, 0x3e, 0x0e, 0x0f};
    for (uint32_t i = 0; i < 20000; ++i) {
        Bytes body(next());
        for (uint8_t& b : body) {
            b = next() < 128 ? static_cast<uint8_t>(next() & 7u) : next();
        }
        if (!body.empty()) body[0] = static_cast<uint8_t>(1u + (next() & 3u));
        f.event(k[next() % 6u], body, 64);
    }
    CHECK(f.hci.devices() <= Hci::kMaxDevices);
    bool closed = true;
    for (uint32_t i = 0; i < f.hci.devices(); ++i) {
        closed &= std::memchr(f.hci.device(i).name, 0, sizeof(Device::name)) != nullptr;
    }
    CHECK(closed);
}

} // namespace

void run_bt_tests() {
    test_start();
    test_silent();
    test_alive();
    test_silent_optional();
    test_events();
    test_search();
    test_crowd();
    test_names();
    test_stop();
    test_queue();
    test_garbage();
}
