// SPDX-License-Identifier: MIT
// Хост Bluetooth с устройствами понарошку: Classic и LE от вызова до отчёта.
#include <cstdint>
#include <cstring>
#include <vector>

#include "net/bt/crypto.h"
#include "net/bt/host.h"

#include "testing.h"

namespace {

using namespace net::bt;
using Bytes = std::vector<uint8_t>;

Bytes operator+(Bytes a, const Bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

constexpr uint8_t kAddr[6] = {1, 2, 3, 4, 5, 0xc6};
const Bytes kAddrB(kAddr, kAddr + 6);
constexpr uint16_t kHandle = 0x2a;

// Дескриптор в 300 байт: ответ SDP и чтение GATT не влезают в один кадр.
Bytes descriptor() {
    Bytes d(300);
    for (uint32_t i = 0; i < d.size(); ++i) {
        d[i] = static_cast<uint8_t>(i * 3u);
    }
    return d;
}

struct World {
    Host host;
    BondStore bonds{};
    uint32_t now = 0;
    int ready = -1, ended = 0;
    std::vector<Bytes> commands, data; // не обработанные
    std::vector<uint16_t> seen;        // все команды подряд
    Bytes opened;
    HidInfo info{};
    std::vector<Bytes> reports;
    int closed = 0;
    // Устройство.
    bool le = false, legacy_pin = false, passkey = false, silent = false, no_hid = false;
    bool bad_key     = false; // забыло сопряжение
    bool garbage     = false;
    bool mute_cancel = false; // событие об отмене LE теряется
    uint8_t type     = 0;
    Bytes key        = Bytes(16, 0x5a);
    Bytes given_key; // что прислал хост
    Bytes pin;
    uint32_t sdp_at = 0;
    Bytes preq, mconfirm;
    uint8_t srand[16] = {9, 9, 1};
    uint32_t tk       = 0;
    Bytes notified;
    int close_asked = 0;

    std::vector<Bytes> outputs; // отчёты устройству
    uint8_t refusal = 6;        // чем отвечать на шифр при bad_key
    uint32_t deaf   = 0;        // просьб проверить ключ, оставленных без ответа

    void start() {
        HostPort p;
        p.self    = this;
        p.command = [](void* s, const uint8_t* d, uint32_t n) {
            World& w = *static_cast<World*>(s);
            w.commands.emplace_back(d, d + n);
            w.seen.push_back(static_cast<uint16_t>(d[0] | d[1] << 8));
            return true;
        };
        p.data = [](void* s, const uint8_t* d, uint32_t n) {
            static_cast<World*>(s)->data.emplace_back(d, d + n);
            return true;
        };
        p.random = [](void*, uint8_t* d, uint32_t n) {
            for (uint32_t i = 0; i < n; ++i) {
                d[i] = static_cast<uint8_t>(0x31 + i);
            }
        };
        p.ready      = [](void* s, bool ok, uint16_t) { static_cast<World*>(s)->ready = ok; };
        p.search_end = [](void* s) { ++static_cast<World*>(s)->ended; };
        p.hid_open   = [](void* s, uint32_t, const HidInfo& i, const uint8_t* d, uint32_t n) {
            static_cast<World*>(s)->opened = Bytes(d, d + n);
            static_cast<World*>(s)->info   = i;
            return true;
        };
        p.hid_report = [](void* s, uint32_t, const uint8_t* d, uint32_t n) { static_cast<World*>(s)->reports.emplace_back(d, d + n); };
        p.hid_close  = [](void* s, uint32_t) { ++static_cast<World*>(s)->closed; };
        host.start(p, bonds, now);
    }
    void event(uint8_t code, const Bytes& body) {
        const Bytes e = Bytes{code, static_cast<uint8_t>(body.size())} + body;
        for (uint32_t at = 0; at < e.size(); at += 16) {
            host.event_packet(&e[at], e.size() - at < 16 ? static_cast<uint32_t>(e.size()) - at : 16, 16);
        }
    }
    static Bytes le16(uint32_t v) { return {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)}; }
    // Кадр L2CAP устройства; piece - байт кадра в одном пакете данных.
    void frame(uint16_t cid, const Bytes& body, uint32_t piece = 27) {
        const Bytes f = le16(static_cast<uint32_t>(body.size())) + le16(cid) + body;
        for (uint32_t at = 0; at < f.size(); at += piece) {
            const uint32_t n = f.size() - at < piece ? static_cast<uint32_t>(f.size()) - at : piece;
            const Bytes a    = le16(kHandle | (at == 0 ? 0x2000u : 0x1000u)) + le16(n) + Bytes(f.begin() + at, f.begin() + at + n);
            for (uint32_t u = 0; u < a.size(); u += 64) {
                host.data_packet(&a[u], a.size() - u < 64 ? static_cast<uint32_t>(a.size()) - u : 64, 64);
            }
        }
    }
    void complete(uint16_t op, const Bytes& body = {}, uint8_t status = 0) { event(0x0e, Bytes{1} + le16(op) + Bytes{status} + body); }
    void status(uint16_t op, uint8_t s = 0) { event(0x0f, Bytes{s, 1} + le16(op)); }
    void link_up() {
        if (le) {
            event(0x3e, Bytes{1, 0} + le16(kHandle) + Bytes{0, type} + kAddrB + Bytes(7));
        } else {
            event(0x03, Bytes{0} + le16(kHandle) + kAddrB + Bytes{1, 0});
        }
    }

    void on_command(const Bytes& c) {
        const uint16_t op = static_cast<uint16_t>(c[0] | c[1] << 8);
        switch (op) {
            case 0x1003:
                complete(op, {0xff, 0xff, 0xff, 0xff, 0x40, 0xff, 0xff, 0xff});
                break;
            case 0x1009:
                complete(op, {0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6});
                break;
            case 0x1005:
                complete(op, {0xfd, 0x03, 0x40, 2, 0, 1, 0});
                break;
            case 0x2002:
                complete(op, {27, 0, 2});
                break;
            case 0x0405:
                status(op);
                if (!silent) link_up();
                if (silent) event(0x03, Bytes{0x04, 0, 0} + kAddrB + Bytes{1, 0});
                break;
            case 0x200d:
                status(op);
                if (!silent) link_up();
                break;
            case 0x200e:
                complete(op);
                if (!mute_cancel) event(0x3e, Bytes{1, 2} + Bytes(17));
                break;
            case 0x0409:
                status(op);
                link_up();
                break;
            case 0x0411:
                status(op);
                if (deaf != 0) {
                    --deaf;
                    break;
                }
                event(0x17, kAddrB);
                break;
            case 0x040b:
                complete(op, kAddrB);
                given_key = Bytes(c.begin() + 9, c.begin() + 25);
                event(0x06, Bytes{static_cast<uint8_t>(bad_key ? 6 : 0)} + le16(kHandle));
                break;
            case 0x040c:
                complete(op, kAddrB);
                event(legacy_pin ? 0x16 : 0x31, kAddrB);
                break;
            case 0x040d:
                complete(op, kAddrB);
                pin = Bytes(c.begin() + 10, c.begin() + 10 + c[9]);
                paired();
                break;
            case 0x042b:
                complete(op, kAddrB);
                if (passkey) {
                    event(0x3b, kAddrB + Bytes{0x40, 0xe2, 0x01, 0x00}); // 123456
                } else {
                    event(0x33, kAddrB + Bytes(4));
                }
                break;
            case 0x042c:
                complete(op, kAddrB);
                paired();
                break;
            case 0x0413:
                status(op);
                event(0x08, Bytes{0} + le16(kHandle) + Bytes{1});
                break;
            case 0x2019: {
                status(op);
                given_key = Bytes(c.begin() + 15, c.begin() + 31);
                event(0x08, Bytes{static_cast<uint8_t>(bad_key ? refusal : 0)} + le16(kHandle) + Bytes{static_cast<uint8_t>(bad_key ? 0 : 1)});
                if (!preq.empty()) {
                    frame(6, Bytes{6} + key);
                    frame(6, {7, 0x34, 0x12, 1, 2, 3, 4, 5, 6, 7, 8});
                }
                break;
            }
            case 0x0406:
                status(op);
                event(0x05, Bytes{0} + le16(kHandle) + Bytes{0x16});
                break;
            default:
                complete(op);
                break;
        }
    }
    void paired() {
        event(0x18, kAddrB + key + Bytes{5});
        event(0x06, Bytes{0} + le16(kHandle));
    }

    void on_data(const Bytes& d) {
        event(0x13, Bytes{1} + le16(kHandle) + le16(1));
        CHECK(static_cast<uint32_t>(d[4] | d[5] << 8) + 8u == d.size());
        const uint16_t cid = static_cast<uint16_t>(d[6] | d[7] << 8);
        const Bytes p(d.begin() + 8, d.end());
        if (cid == 1) on_signal(p);
        if (cid == 0x80) on_sdp(p);
        if (cid == 0x82) outputs.push_back(p);
        if (cid == 4) on_att(p);
        if (cid == 6) on_smp(p);
    }
    void on_signal(const Bytes& p) {
        if (p[0] == 2) { // канал: номер устройства 0x80 + служба
            const uint8_t ours = p[6];
            frame(1, Bytes{3, p[1], 8, 0, static_cast<uint8_t>(ours + 0x40), 0, ours, 0, 0, 0, 0, 0});
            frame(1, Bytes{4, 7, 8, 0, ours, 0, 0, 0, 1, 2, 0x30, 0});
        } else if (p[0] == 4) {
            frame(1, Bytes{5, p[1], 6, 0, static_cast<uint8_t>(p[4] - 0x40), 0, 0, 0, 0, 0});
        } else if (p[0] == 3 && p[8] == 0) { // наш канал принят
            frame(1, Bytes{4, 8, 4, 0, p[4], 0, 0, 0});
        } else if (p[0] == 6) {
            ++close_asked;
            frame(1, Bytes{7, p[1], 4, 0} + Bytes(p.begin() + 4, p.end()));
        }
    }
    void on_sdp(const Bytes& p) {
        Bytes all;
        if (p[8] == 0x12) {
            all = {0x35, 0x0e, 0x35, 0x0c, 0x09, 0x02, 0x01, 0x09, 0x04, 0x6d, 0x09, 0x02, 0x02, 0x09, 0xb0, 0x12};
        } else if (!no_hid) {
            const Bytes d   = descriptor();
            const auto wrap = [](uint8_t head, const Bytes& b) { return Bytes{head, static_cast<uint8_t>(b.size() >> 8), static_cast<uint8_t>(b.size())} + b; };
            all             = wrap(0x36, wrap(0x36, Bytes{0x09, 0x02, 0x06} + wrap(0x36, wrap(0x36, Bytes{0x08, 0x22} + wrap(0x26, d)))));
        } else {
            all = {0x35, 0x00};
        }
        const uint32_t max = static_cast<uint32_t>(p[10] << 8 | p[11]);
        if (p.back() == 0) sdp_at = 0;
        const uint32_t left  = static_cast<uint32_t>(all.size()) - sdp_at;
        const uint32_t n     = left < max ? left : max;
        const bool more      = n < left;
        Bytes a              = {7, p[1], p[2], 0, 0, 0, static_cast<uint8_t>(n)};
        a                    = a + Bytes(all.begin() + sdp_at, all.begin() + sdp_at + n) + (more ? Bytes{2, 0xbe, 0xef} : Bytes{0});
        sdp_at              += n;
        frame(0x40, a, 339);
    }

    void on_smp(const Bytes& p) {
        if (p[0] == 1) {
            preq = p;
            frame(6, presp());
            if (passkey) return;
        } else if (p[0] == 3) {
            mconfirm = p;
            if (!passkey) confirm();
        } else if (p[0] == 4) {
            CHECK(Bytes(p.begin() + 1, p.end()) == Bytes(random_ours, random_ours + 16));
            frame(6, Bytes{4} + Bytes(srand, srand + 16));
        }
    }
    Bytes presp() const { return {2, static_cast<uint8_t>(passkey ? 2 : 3), 0, static_cast<uint8_t>(passkey ? 5 : 1), 16, 0, 1}; }
    uint8_t random_ours[16] = {0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40};
    void confirm() {
        uint8_t k[16] = {static_cast<uint8_t>(tk), static_cast<uint8_t>(tk >> 8), static_cast<uint8_t>(tk >> 16)};
        uint8_t req[7], rsp[7], out[16];
        std::memcpy(req, preq.data(), 7);
        std::memcpy(rsp, presp().data(), 7);
        PairingAddresses a{{0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6}, {}, 0, type};
        std::memcpy(a.responder, kAddr, 6);
        pairing_confirm(k, random_ours, req, rsp, a, out);
        CHECK(garbage || std::memcmp(out, &mconfirm[1], 16) == 0);
        pairing_confirm(k, srand, req, rsp, a, out);
        frame(6, Bytes{3} + Bytes(out, out + 16));
    }

    // Таблица: служба 20-32, карта 22, отчёт 1 ввод 24 (CCCD 25, номер 26),
    // отчёт 2 вывод 28 (номер 29), отчёт 3 ввод 31 (CCCD 32, номера нет).
    void on_att(const Bytes& p) {
        const uint16_t h             = p.size() >= 3 ? static_cast<uint16_t>(p[1] | p[2] << 8) : uint16_t{0};
        const Bytes map              = descriptor();
        constexpr uint32_t kTheirMtu = 100;
        switch (p[0]) {
            case 2:
                frame(4, {3, kTheirMtu, 0});
                break;
            case 6:
                if (no_hid) {
                    frame(4, {1, 6, 1, 0, 0x0a});
                } else {
                    frame(4, {7, 20, 0, 32, 0});
                }
                break;
            case 4: {
                static constexpr uint16_t kTable[][2] = {{20, 0x2800}, {21, 0x2803}, {22, 0x2a4b}, {23, 0x2803}, {24, 0x2a4d}, {25, 0x2902}, {26, 0x2908},
                                                         {27, 0x2803}, {28, 0x2a4d}, {29, 0x2908}, {30, 0x2803}, {31, 0x2a4d}, {32, 0x2902}};
                Bytes a                               = {5, 1};
                for (const auto& row : kTable) {
                    if (row[0] >= h && a.size() < 22) a = a + le16(row[0]) + le16(row[1]);
                }
                frame(4, a);
                break;
            }
            case 8:
                frame(4, {9, 9, 5, 0, 2, 0x5e, 0x04, 0x13, 0x0b, 1, 0});
                break;
            case 0x0a:
                if (h == 26) frame(4, {0x0b, 1, 1});
                if (h == 29) frame(4, {0x0b, 2, 2});
                if (h == 22) frame(4, Bytes{0x0b} + Bytes(map.begin(), map.begin() + kTheirMtu - 1));
                break;
            case 0x0c: {
                const uint32_t at = static_cast<uint32_t>(p[3] | p[4] << 8);
                const uint32_t n  = map.size() - at < kTheirMtu - 1 ? static_cast<uint32_t>(map.size()) - at : kTheirMtu - 1;
                frame(4, Bytes{0x0d} + Bytes(map.begin() + at, map.begin() + at + n));
                break;
            }
            case 0x12:
                notified.push_back(static_cast<uint8_t>(h));
                frame(4, {0x13});
                break;
            default:
                break;
        }
    }

    void run(uint32_t steps, uint32_t us = 2000) {
        for (uint32_t i = 0; i < steps; ++i) {
            now += us;
            host.step(now);
            std::vector<Bytes> c, d;
            c.swap(commands);
            d.swap(data);
            for (const Bytes& b : c) {
                on_command(b);
            }
            for (const Bytes& b : d) {
                on_data(b);
            }
        }
    }
    uint32_t count(uint16_t op) const {
        uint32_t n = 0;
        for (const uint16_t s : seen) {
            n += s == op ? 1u : 0u;
        }
        return n;
    }
    Device device(DeviceKind kind) const {
        Device d{};
        std::memcpy(d.addr, kAddr, 6);
        d.le        = le;
        d.addr_type = type;
        d.kind      = kind;
        std::memcpy(d.name, "Test device", 12);
        return d;
    }
};

void test_crypto() {
    // FIPS-197, приложение B.
    const uint8_t key[16]  = {0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c};
    const uint8_t in[16]   = {0x32, 0x43, 0xf6, 0xa8, 0x88, 0x5a, 0x30, 0x8d, 0x31, 0x31, 0x98, 0xa2, 0xe0, 0x37, 0x07, 0x34};
    const uint8_t want[16] = {0x39, 0x25, 0x84, 0x1d, 0x02, 0xdc, 0x09, 0xfb, 0xdc, 0x11, 0x85, 0x97, 0x19, 0x6a, 0x0b, 0x32};
    uint8_t out[16];
    aes128(key, in, out);
    CHECK(std::memcmp(out, want, 16) == 0);
    // Примеры спецификации Bluetooth, том 3, часть H, 2.2.3 и 2.2.4.
    const uint8_t zero[16] = {};
    const uint8_t r[16]    = {0xe0, 0x2e, 0x70, 0xc6, 0x4e, 0x27, 0x88, 0x63, 0x0e, 0x6f, 0xad, 0x56, 0x21, 0xd5, 0x83, 0x57};
    const uint8_t req[7]   = {0x01, 0x01, 0x00, 0x00, 0x10, 0x07, 0x07};
    const uint8_t rsp[7]   = {0x02, 0x03, 0x00, 0x00, 0x08, 0x00, 0x05};
    const PairingAddresses a{{0xa6, 0xa5, 0xa4, 0xa3, 0xa2, 0xa1}, {0xb6, 0xb5, 0xb4, 0xb3, 0xb2, 0xb1}, 1, 0};
    const uint8_t c1[16] = {0x86, 0x3b, 0xf1, 0xbe, 0xc5, 0x4d, 0xa7, 0xd2, 0xea, 0x88, 0x89, 0x87, 0xef, 0x3f, 0x1e, 0x1e};
    pairing_confirm(zero, r, req, rsp, a, out);
    CHECK(std::memcmp(out, c1, 16) == 0);
    const uint8_t r1[16] = {0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x00};
    const uint8_t r2[16] = {0x00, 0xff, 0xee, 0xdd, 0xcc, 0xbb, 0xaa, 0x99, 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01};
    const uint8_t s1[16] = {0x62, 0xa0, 0x6d, 0x79, 0xae, 0x16, 0x42, 0x5b, 0x9b, 0xf4, 0xb0, 0xe8, 0xf0, 0xe1, 0x1f, 0x9a};
    pairing_key(zero, r1, r2, out);
    CHECK(std::memcmp(out, s1, 16) == 0);
}

// Classic: код на клавиатуре, описание по частям, отчёт; потом устройство
// подключается само, отключение, забывание.
void test_classic() {
    static World w;
    w.passkey = true;
    w.start();
    w.run(20);
    CHECK_EQ(w.ready, 1);
    CHECK_EQ(w.count(0x0c1a), 0u);
    CHECK(w.host.connect(w.device(DeviceKind::Keyboard)));
    CHECK(!w.host.connect(w.device(DeviceKind::Keyboard)));
    w.run(20);
    CHECK(w.host.attempt().phase == Phase::Passkey);
    CHECK_EQ(w.host.attempt().passkey, 123456u);
    CHECK_EQ(w.host.attempt().digits, 6);
    w.paired(); // код набран
    w.run(40);
    CHECK(w.host.attempt().phase == Phase::Done);
    CHECK(w.opened == descriptor());
    CHECK_EQ(w.info.vid, 0x046d);
    CHECK_EQ(w.info.pid, 0xb012);
    CHECK(w.info.kind == DeviceKind::Keyboard);
    CHECK_EQ(w.close_asked, 1); // канал SDP закрыт
    CHECK(w.host.connected(0));
    CHECK(std::memcmp(w.bonds.bond[0].key, w.key.data(), 16) == 0);
    CHECK(std::strcmp(w.bonds.bond[0].name, "Test device") == 0);
    CHECK_EQ(w.count(0x0c1a), 1u);
    w.frame(0x42, {0xa1, 1, 2, 3});
    w.frame(0x41, {0xa1, 9});
    CHECK_EQ(w.reports.size(), 1u);
    CHECK(w.reports[0] == (Bytes{1, 2, 3}));
    static constexpr uint8_t kOutput[] = {0x10, 0xff, 7};
    CHECK(w.host.hid_send(0, kOutput, sizeof(kOutput)) && !w.host.hid_send(1, kOutput, sizeof(kOutput)));
    w.run(1);
    CHECK(w.outputs == std::vector<Bytes>{(Bytes{0xa2, 0x10, 0xff, 7})});
    CHECK_EQ(w.host.broken() + w.host.strange() + w.host.lost_sends(), 0u);

    // Устройство ушло и вернулось: каналы открывает само, ключ из записи.
    w.event(0x05, Bytes{0} + World::le16(kHandle) + Bytes{0x08});
    CHECK_EQ(w.closed, 1);
    CHECK(!w.host.connected(0));
    w.opened.clear();
    w.event(0x04, kAddrB + Bytes{0, 0, 0, 1});
    w.run(8, 200000);
    CHECK(w.given_key == w.key);
    w.frame(1, {2, 1, 4, 0, 0x11, 0, 0x81, 0});
    w.frame(1, {2, 2, 4, 0, 0x13, 0, 0x82, 0});
    w.run(40);
    CHECK(w.host.connected(0));
    CHECK(w.opened == descriptor());
    CHECK_EQ(w.count(0x0405), 1u);

    // Просьба проверить ключ пропала - повтор; три подряд - соединение закрыто,
    // но следующий вызов устройства принят.
    w.event(0x05, Bytes{0} + World::le16(kHandle) + Bytes{0x08});
    w.deaf = 1;
    w.event(0x04, kAddrB + Bytes{0, 0, 0, 1});
    w.run(60, 200000);
    CHECK(w.host.connected(0));
    w.event(0x05, Bytes{0} + World::le16(kHandle) + Bytes{0x08});
    w.deaf = 3;
    w.event(0x04, kAddrB + Bytes{0, 0, 0, 1});
    w.run(80, 200000);
    CHECK(!w.host.connected(0));
    CHECK_EQ(w.deaf, 0u);
    w.event(0x04, kAddrB + Bytes{0, 0, 0, 1});
    w.run(60, 200000);
    CHECK(w.host.connected(0));
    CHECK_EQ(w.count(0x040a), 0u);
    w.closed = 1;

    // Отключённое пользователем само не возвращается, чужое - тоже.
    w.host.disconnect_bond(0);
    w.run(5);
    CHECK(!w.host.connected(0));
    CHECK_EQ(w.closed, 2);
    w.event(0x04, kAddrB + Bytes{0, 0, 0, 1});
    w.run(3);
    CHECK_EQ(w.count(0x040a), 1u);
    CHECK(w.host.connect_bond(0));
    w.run(60);
    CHECK(w.host.connected(0));
    w.host.forget(0);
    w.run(5);
    CHECK_EQ(w.bonds.bond[0].flags, 0);
    CHECK_EQ(w.closed, 3);
    w.event(0x04, kAddrB + Bytes{0, 0, 0, 1});
    w.run(3);
    CHECK_EQ(w.count(0x040a), 2u);
}

// Старое сопряжение: у мыши код 0000, клавиатуре - случайный.
void test_classic_pin() {
    for (const bool keyboard : {false, true}) {
        static World w;
        w            = World{};
        w.legacy_pin = true;
        w.start();
        w.run(20);
        CHECK(w.host.connect(w.device(keyboard ? DeviceKind::Keyboard : DeviceKind::Mouse)));
        w.run(60);
        CHECK(w.host.attempt().phase == Phase::Done);
        CHECK_EQ(w.pin.size(), 4u);
        CHECK((w.pin == Bytes{'0', '0', '0', '0'}) != keyboard);
    }
}

// Мышь с кодом 0000 ключа не хранит: вернулась - каналы открывает сама, без
// проверки, и описание читается после них. Клавиатуре проверка обязательна.
void test_keyless_mouse() {
    for (const bool keyboard : {false, true}) {
        static World w;
        w            = World{};
        w.legacy_pin = true;
        w.start();
        w.run(20);
        CHECK(w.host.connect(w.device(keyboard ? DeviceKind::Keyboard : DeviceKind::Mouse)));
        w.run(60);
        CHECK(w.host.connected(0));
        w.bonds.bond[0].key_type = 0;
        w.event(0x05, Bytes{0} + World::le16(kHandle) + Bytes{0x08});
        w.bad_key = true;
        w.refusal = 5;
        w.opened.clear();
        w.reports.clear();
        const uint32_t checks = w.count(0x0411);
        w.event(0x04, kAddrB + Bytes{0, 0, 0, 1});
        w.run(2);
        w.frame(1, {2, 1, 4, 0, 0x11, 0, 0x81, 0});
        w.run(100);
        CHECK(w.opened.empty());
        if (!keyboard) w.frame(1, {2, 2, 4, 0, 0x13, 0, 0x82, 0});
        w.run(keyboard ? 400 : 40);
        CHECK(w.host.connected(0) != keyboard);
        CHECK(w.opened.empty() == keyboard);
        CHECK_EQ(w.count(0x0411) - checks, keyboard ? 1u : 0u);
        w.frame(0x42, {0xa1, 1, 2, 3});
        CHECK_EQ(w.reports.size(), keyboard ? 0u : 1u);
        if (keyboard) continue;
        // Каналов не открыла - через две секунды описание, затем каналы от нас.
        w.event(0x05, Bytes{0} + World::le16(kHandle) + Bytes{0x08});
        w.event(0x04, kAddrB + Bytes{0, 0, 0, 1});
        w.run(80, 100000);
        CHECK(w.host.connected(0));
        // Вызываем мы.
        w.host.disconnect_bond(0);
        w.run(10);
        CHECK(w.host.connect_bond(0));
        w.run(60);
        CHECK(w.host.connected(0));
        CHECK_EQ(w.count(0x0411), checks);
    }
}

void test_failures() {
    static World w;
    // Не отвечает.
    w        = World{};
    w.silent = true;
    w.start();
    w.run(20);
    CHECK(w.host.connect(w.device(DeviceKind::Mouse)));
    w.run(10);
    CHECK(w.host.attempt().phase == Phase::Failed && w.host.attempt().fault == Fault::NoAnswer);
    // LE молчит: вызов снимается по сроку.
    w.le = true;
    CHECK(w.host.connect(w.device(DeviceKind::Mouse)));
    w.run(30, 1000000);
    CHECK(w.host.attempt().phase == Phase::Failed && w.host.attempt().fault == Fault::NoAnswer);
    CHECK_EQ(w.count(0x200e), 1u);
    // Нет службы HID: ключ не сохраняется.
    for (const bool le : {false, true}) {
        w        = World{};
        w.le     = le;
        w.no_hid = true;
        w.start();
        w.run(20);
        CHECK(w.host.connect(w.device(DeviceKind::Mouse)));
        w.run(60);
        CHECK(w.host.attempt().phase == Phase::Failed && w.host.attempt().fault == Fault::NoHid);
        CHECK_EQ(w.bonds.bond[0].flags, 0);
        CHECK_EQ(w.count(0x0406), 1u);
    }
    // Адаптер выдернут посреди подключения.
    w = World{};
    w.start();
    w.run(20);
    CHECK(w.host.connect(w.device(DeviceKind::Mouse)));
    w.run(3);
    w.host.stop();
    CHECK(w.host.attempt().phase == Phase::Failed && w.host.attempt().fault == Fault::Lost);
    CHECK(!w.host.pair_again());
    // Сохранённый ключ не подошёл (сменили адаптер): новое сопряжение по слову.
    w = World{};
    w.start();
    w.run(20);
    CHECK(w.host.connect(w.device(DeviceKind::Mouse)));
    w.run(60);
    CHECK(w.host.connected(0));
    w.host.disconnect_bond(0);
    w.run(10);
    w.bad_key = true;
    CHECK(w.host.connect_bond(0));
    w.run(20);
    CHECK(w.host.can_pair_again());
    w.bad_key = false;
    CHECK(w.host.pair_again());
    w.run(60);
    CHECK(w.host.connected(0) && w.host.pairs());
    CHECK_EQ(w.bonds.bond[1].flags, 0);
}

void test_le() {
    static World w;
    w.le      = true;
    w.type    = 1;
    w.passkey = true;
    w.start();
    w.run(20);
    CHECK_EQ(w.count(0x200d), 0u); // ждать некого
    CHECK(w.host.connect(w.device(DeviceKind::Keyboard)));
    w.run(20);
    CHECK(w.host.attempt().phase == Phase::Passkey);
    CHECK_EQ(w.host.attempt().digits, 6);
    w.tk = w.host.attempt().passkey;
    w.confirm(); // код набран
    w.run(80);
    CHECK(w.host.attempt().phase == Phase::Done);
    CHECK(w.opened == descriptor());
    CHECK_EQ(w.info.vid, 0x045e);
    CHECK_EQ(w.info.pid, 0x0b13);
    CHECK(w.notified == (Bytes{25, 32}));
    const Bond& b = w.bonds.bond[0];
    CHECK_EQ(b.flags, kBondUsed | kBondLe | kBondRandom);
    CHECK(std::memcmp(b.key, w.key.data(), 16) == 0);
    CHECK(b.ediv[0] == 0x34 && b.rand[7] == 8);
    // Отчёт с номером и без номера; номер 2 - вывод, оттуда не читаем.
    w.frame(4, {0x1b, 24, 0, 7, 8});
    w.frame(4, {0x1b, 31, 0, 9});
    w.frame(4, {0x1b, 28, 0, 9});
    CHECK_EQ(w.reports.size(), 2u);
    CHECK(w.reports[0] == (Bytes{1, 7, 8}) && w.reports[1] == Bytes{9});
    // Интервал по просьбе устройства.
    w.frame(5, {0x12, 1, 8, 0, 9, 0, 10, 0, 30, 0, 200, 0});
    w.run(3);
    CHECK_EQ(w.count(0x2013), 1u);

    // Ушло - адаптер ждёт его по списку, ключ из записи.
    w.preq.clear();
    w.event(0x05, Bytes{0} + World::le16(kHandle) + Bytes{0x08});
    w.opened.clear();
    w.run(1000);
    CHECK_EQ(w.count(0x2011), 1u);
    CHECK_EQ(w.count(0x200d), 2u);
    CHECK(w.given_key == w.key);
    CHECK(w.host.connected(0));
    CHECK(w.opened == descriptor());

    // Связь оборвалась до шифра: ключ ни при чём, устройство ждём дальше.
    w.bad_key = true;
    w.refusal = 0x3e;
    w.event(0x05, Bytes{0} + World::le16(kHandle) + Bytes{0x08});
    w.run(12000);
    CHECK(w.count(0x200d) > 4u);
    CHECK(!w.host.connected(0));
    w.bad_key = false;
    w.refusal = 6;
    w.run(2000);
    CHECK(w.host.connected(0));
    w.seen.clear();

    // Устройство забыло сопряжение: отказ один, следующая попытка - через минуту.
    w.bad_key = true;
    w.event(0x05, Bytes{0} + World::le16(kHandle) + Bytes{0x08});
    w.run(3000);
    CHECK_EQ(w.count(0x200d), 1u);
    CHECK(!w.host.connected(0));
    w.bad_key = false;
    w.run(32000);
    CHECK_EQ(w.count(0x200d), 2u);
    CHECK(w.host.connected(0));

    // Поток просьб об интервале команду разрыва не вытесняет.
    w.seen.clear();
    for (uint32_t i = 0; i < 40; ++i) {
        w.frame(5, {0x12, 1, 8, 0, 9, 0, 10, 0, 30, 0, 200, 0});
    }
    w.host.disconnect_bond(0);
    w.run(20);
    CHECK_EQ(w.count(0x2013), 1u);
    CHECK_EQ(w.count(0x0406), 1u);
}

// Разрыв с кодом 3D до готовности - ключ другой, по кругу не ходит.
void test_wrong_code() {
    static World w;
    w.le                  = true;
    w.silent              = true;
    w.bonds.bond[0].flags = kBondUsed | kBondLe;
    std::memcpy(w.bonds.bond[0].addr, kAddr, 6);
    w.start();
    w.run(1000);
    w.link_up();
    w.event(0x05, Bytes{0} + World::le16(kHandle) + Bytes{0x3d});
    w.run(3000);
    CHECK_EQ(w.count(0x200d), 1u);
    w.run(30000);
    CHECK_EQ(w.count(0x200d), 2u);
}

// Адаптер потерял событие об отмене LE; потом замолчал совсем.
void test_lost_events() {
    static World w;
    w.start();
    w.run(20);
    CHECK(w.host.connect(w.device(DeviceKind::Mouse)));
    w.run(60);
    CHECK(w.host.connected(0));
    CHECK_EQ(w.count(0x0c37), 1u);
    // Об обрыве не сказано, устройство соединилось заново.
    w.event(0x04, kAddrB + Bytes{0, 0, 0, 1});
    w.run(60, 200000);
    CHECK(w.host.connected(0));
    CHECK_EQ(w.closed, 1);
    // Молчит: после пяти команд подряд адаптер объявлен молчащим.
    for (uint32_t i = 0; i < 8; ++i) {
        w.host.disconnect_bond(i % 2u);
        w.host.connect_bond(0);
        for (uint32_t k = 0; k < 20; ++k) {
            w.now += 200000;
            w.host.step(w.now);
        }
    }
    CHECK_EQ(w.ready, 0);
    CHECK(!w.host.connected(0));
    CHECK_EQ(w.closed, 2);

    static World c;
    c.le                  = true;
    c.silent              = true;
    c.bonds.bond[2].flags = kBondUsed | kBondLe;
    c.mute_cancel         = true;
    c.start();
    c.run(1000);
    CHECK(c.host.search());
    c.run(20);
    CHECK_EQ(c.count(0x0401), 0u);
    c.run(20, 200000);
    CHECK_EQ(c.count(0x0401), 1u);
}

// Перед перезапуском платы: соединение закрыто, потом сброс адаптера; молчит
// устройство - сброс по сроку.
void test_shut_down() {
    static World w;
    w.start();
    w.run(20);
    static World idle;
    idle.start();
    CHECK(!idle.host.shut_down()); // ещё запускается
    idle.run(20);
    CHECK(idle.host.shut_down()); // адаптер ничем не занят
    CHECK(w.host.connect(w.device(DeviceKind::Mouse)));
    w.run(80);
    CHECK(w.host.connected(0));
    w.seen.clear();
    CHECK(!w.host.shut_down());
    for (uint32_t i = 0; i < 300 && !w.host.shut_down(); ++i) {
        w.run(1);
    }
    CHECK(w.host.shut_down());
    CHECK_EQ(w.seen.size(), 2u);
    CHECK_EQ(w.count(0x0406), 1u);
    CHECK_EQ(w.count(0x0c03), 1u);
}

// Поиск при фоновом ожидании LE: ожидание снимается и потом возвращается.
void test_search_pauses_background() {
    static World w;
    w.le                  = true;
    w.silent              = true;
    w.bonds.bond[2].flags = kBondUsed | kBondLe;
    w.start();
    w.run(1000);
    CHECK_EQ(w.count(0x200d), 1u);
    CHECK(w.host.search());
    CHECK(w.host.searching());
    w.run(10);
    CHECK_EQ(w.count(0x200e), 1u);
    CHECK_EQ(w.count(0x0401), 1u);
    CHECK(w.host.searching());
    w.host.stop_search();
    w.run(20);
    CHECK_EQ(w.ended, 1);
    w.run(1000);
    CHECK_EQ(w.count(0x200d), 2u);
}

// Случайные данные и события на живом соединении.
void test_garbage() {
    static World w;
    w.garbage = true;
    w.start();
    w.run(20);
    uint32_t seed   = 11;
    const auto next = [&] { return static_cast<uint8_t>((seed = seed * 1664525u + 1013904223u) >> 24); };
    for (uint32_t round = 0; round < 400; ++round) {
        w.le = (round & 1u) != 0;
        w.preq.clear();
        w.host.connect(w.device(DeviceKind::Mouse));
        w.run(round % 40u);
        for (uint32_t i = 0; i < 50; ++i) {
            Bytes b(next() % 60u);
            for (uint8_t& v : b) {
                v = next() < 160 ? static_cast<uint8_t>(next() & 15u) : next();
            }
            static constexpr uint16_t kCids[] = {1, 4, 5, 6, 0x40, 0x41, 0x42};
            w.frame(kCids[next() % 7u], b, 1u + next() % 64u);
            static constexpr uint8_t kEvents[] = {0x04, 0x06, 0x08, 0x13, 0x16, 0x17, 0x18, 0x31, 0x33, 0x34, 0x3b, 0x3e, 0x30};
            if (next() < 60) w.event(kEvents[next() % 13u], b);
            w.commands.clear();
            w.data.clear();
        }
        w.run(5);
        w.event(0x05, Bytes{0} + World::le16(kHandle) + Bytes{0x08});
        w.run(40, 200000);
    }
    CHECK(w.host.hci().ready());
}

} // namespace

void run_bt_host_tests() {
    test_crypto();
    test_classic();
    test_classic_pin();
    test_keyless_mouse();
    test_failures();
    test_le();
    test_wrong_code();
    test_lost_events();
    test_search_pauses_background();
    test_shut_down();
    test_garbage();
}
