// SPDX-License-Identifier: MIT
// Мост ESP32-C3 с ПК, прошивка esp32bridge:
//   bridge_tool COM5 [секунд на замер]   скорость и задержка (каналы Bench)
//   bridge_tool COM5 at [порт]           канал AT на 127.0.0.1, по умолчанию 2323;
//                                        подключение к порту + 1 - RTS снят
//   bridge_tool COM5 bt [секунд]         устройства Bluetooth LE рядом
//   bridge_tool COM5 hid секунд [адрес [random]]  отчёты; с адресом - подключить
//   bridge_tool COM5 forget адрес [random]        стереть сопряжение
// Задержка - LINK ping/pong, без нагрузки и под закачкой. Только Windows.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <winsock2.h>

#include <windows.h>
// После windows.h.
#include <timeapi.h>

#include "net/bridge/control.h"
#include "net/bridge/mux.h"

#include "bridge_com.h"

namespace {

using namespace bridge_pc;
using namespace net::bridge;

struct Side {
    Com com;
    Mux mux;
    uint32_t sessions = 0;
    double pinged     = 0; // 0 - ответ получен
    double begun      = now_us();
    std::vector<double> pings;

    uint64_t echo_sent = 0, echo_got = 0, sunk = 0, got = 0, wrong = 0;
    uint64_t echo_limit = 0, sink_limit = 0;
    std::vector<std::vector<uint8_t>> asks;
    bool scanned = false;
    std::vector<double> reports; // время прихода, мкс

    template <class T>
    void ask(const T& message) {
        const uint8_t* const p = reinterpret_cast<const uint8_t*>(&message);
        asks.emplace_back(p, p + sizeof(message));
    }

    static Side& of(void* self) { return *static_cast<Side*>(self); }
    static uint8_t byte_at(uint64_t at) { return static_cast<uint8_t>(at * 7u); }

    static uint32_t fill(uint8_t* out, uint32_t cap, uint64_t& at, uint64_t limit) {
        const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(cap, limit - at));
        for (uint32_t i = 0; i < n; ++i) {
            out[i] = byte_at(at + i);
        }
        at += n;
        return n;
    }
    void check(const uint8_t* p, uint32_t n, uint64_t& at) {
        for (uint32_t i = 0; i < n; ++i) {
            wrong += p[i] != byte_at(at + i) ? 1u : 0u;
        }
        at += n;
    }

    void start() {
        Events e;
        e.self    = this;
        e.session = [](void* self, bool up) {
            of(self).sessions += up ? 1u : 0u;
            of(self).pinged    = 0;
        };
        e.pong = [](void* self, uint32_t) {
            Side& s = of(self);
            s.pings.push_back(now_us() - s.pinged);
            s.pinged = 0;
        };
        mux.start(static_cast<uint32_t>(now_us()) | 1u, e);
        Port echo;
        echo.self = this;
        echo.pull = [](void* self, uint8_t* out, uint32_t cap) { return fill(out, cap, of(self).echo_sent, of(self).echo_limit); };
        echo.take = [](void* self, const uint8_t* p, uint32_t n) { of(self).check(p, n, of(self).echo_got); };
        echo.room = [](void*) { return uint32_t{32768}; };
        mux.attach(Channel::Net0, echo);
        Port sink = echo;
        sink.pull = [](void* self, uint8_t* out, uint32_t cap) { return fill(out, cap, of(self).sunk, of(self).sink_limit); };
        sink.take = [](void*, const uint8_t*, uint32_t) {};
        mux.attach(Channel::Net1, sink);
        Port source = sink;
        source.pull = [](void*, uint8_t*, uint32_t) { return uint32_t{0}; };
        source.take = [](void* self, const uint8_t* p, uint32_t n) { of(self).check(p, n, of(self).got); };
        mux.attach(Channel::Net2, source);
        Port ctrl = source;
        ctrl.room = nullptr;
        ctrl.take = [](void* self, const uint8_t* p, uint32_t n) { of(self).told(p, n); };
        ctrl.pull = [](void* self, uint8_t* out, uint32_t) {
            auto& asks = of(self).asks;
            if (asks.empty()) return uint32_t{0};
            const uint32_t n = static_cast<uint32_t>(asks.front().size());
            std::copy_n(asks.front().data(), n, out);
            asks.erase(asks.begin());
            return n;
        };
        mux.attach(Channel::Ctrl, ctrl);
        Port hid = ctrl;
        hid.pull = nullptr;
        hid.take = [](void* self, const uint8_t* p, uint32_t n) {
            Side& s = of(self);
            s.reports.push_back(now_us());
            std::printf("%8.3f  report %u:", (s.reports.back() - s.begun) / 1e6, p[0]);
            for (uint32_t i = 1; i < n; ++i) {
                std::printf(" %02x", p[i]);
            }
            std::printf("\n");
        };
        mux.attach(Channel::Hid, hid);
    }

    void told(const uint8_t* p, uint32_t n) {
        const Tell kind = n != 0 ? static_cast<Tell>(p[0]) : Tell{};
        StateTell s;
        BtFoundTell b;
        if (kind == Tell::State && n == sizeof(s)) {
            std::memcpy(&s, p, n);
            std::printf("module: up %.1f s, reset reason %u, damaged frames %u, lost sessions %u, heap %u, least %u\n", s.uptime_ms / 1e3, s.reset_reason,
                        s.damaged, s.restarts, s.heap, s.heap_least);
        } else if (kind == Tell::BtFound && n == sizeof(b)) {
            std::memcpy(&b, p, n);
            const uint8_t* const a = b.address;
            std::printf("%02x:%02x:%02x:%02x:%02x:%02x %s %4d dBm  look %04x  %s  %.32s\n", a[5], a[4], a[3], a[2], a[1], a[0],
                        b.address_kind == 0 ? "public" : "random", b.rssi, b.appearance, b.hid ? "HID" : "   ", b.name);
        } else if (kind == Tell::BtState && n == sizeof(BtStateTell)) {
            BtStateTell t;
            std::memcpy(&t, p, n);
            static const char* const kLife[] = {"connecting", "ready", "lost", "failed"};
            const uint8_t* const a           = t.address;
            std::printf("%8.3f  device %u %s, %02x:%02x:%02x:%02x:%02x:%02x, error %u, interval %.2f ms, latency %u\n", (now_us() - begun) / 1e6, t.device,
                        static_cast<uint32_t>(t.life) < 4 ? kLife[static_cast<uint32_t>(t.life)] : "?", a[5], a[4], a[3], a[2], a[1], a[0], t.error,
                        t.interval * 1.25, t.latency);
        } else if (kind == Tell::BtDevice && n == sizeof(BtDeviceTell)) {
            BtDeviceTell t;
            std::memcpy(&t, p, n);
            std::printf("%8.3f  device %u: %04x:%04x version %04x, descriptor %u bytes, %.32s\n", (now_us() - begun) / 1e6, t.device, t.vid, t.pid, t.version,
                        t.bytes, t.name);
        } else if (kind == Tell::BtDescriptor && n > BtDescriptorTell::kHead) {
            std::printf("          descriptor:");
            for (uint32_t i = BtDescriptorTell::kHead; i < n; ++i) {
                std::printf(" %02x", p[i]);
            }
            std::printf("\n");
        } else if (kind == Tell::BtScanned) {
            scanned = true;
        }
    }

    void step() {
        uint8_t frame[kFrameWire];
        while (com.idle()) {
            const uint32_t out = mux.send(frame, static_cast<uint32_t>(static_cast<uint64_t>(now_us())));
            if (out == 0) break;
            com.write(frame, out);
        }
        const uint8_t* p = nullptr;
        const uint32_t n = com.read(p, 1);
        if (n == 0) return;
        const uint32_t was = mux.damaged();
        mux.receive(p, n);
        if (mux.damaged() != was && sessions != 0) spoiled(p, n);
    }

    // Порченый кадр посреди сеанса: принятое - в файл, найти чужие байты.
    void spoiled(const uint8_t* p, uint32_t n) {
        std::printf("damaged frame at %.1f s, %u bytes in bridge_damaged.bin\n", (now_us() - begun) / 1e6, n);
        if (std::FILE* f = std::fopen("bridge_damaged.bin", "ab")) {
            std::fwrite(p, 1, n, f);
            std::fclose(f);
        }
    }

    // Крутить связь указанное время, посылая ping раз в 5 мс.
    double run(double seconds) {
        pings.clear();
        const double start = now_us();
        double next        = start;
        while (now_us() - start < seconds * 1e6) {
            if (mux.up() && pinged == 0 && now_us() >= next) {
                pinged = now_us();
                next   = pinged + 5000;
                mux.ping(1);
            }
            step();
        }
        return (now_us() - start) / 1e6;
    }

    void report(const char* what, double kbps) {
        std::sort(pings.begin(), pings.end());
        const size_t n = pings.size();
        std::printf("%-22s", what);
        if (kbps >= 0) {
            std::printf(" %7.1f KB/s", kbps);
        } else {
            std::printf("             ");
        }
        if (n != 0) std::printf("   ping %zu: median %.2f, 99%% %.2f, worst %.2f ms", n, pings[n / 2] / 1e3, pings[n * 99 / 100] / 1e3, pings[n - 1] / 1e3);
        std::printf("\n");
    }
};

// Канал AT как порт TCP для терминала. Пауза приёма - отдельным портом: если
// терминал просто не читает, Windows копит за него мегабайты.
class Terminal {
public:
    bool start(Side& side, uint16_t port) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
        if (!serve(server_, port) || !serve(rts_server_, static_cast<uint16_t>(port + 1u))) return false;
        Port at;
        at.self = this;
        at.pull = [](void* self, uint8_t* out, uint32_t cap) {
            Terminal& t = *static_cast<Terminal*>(self);
            if (t.client_ == INVALID_SOCKET) return uint32_t{0};
            const int n = recv(t.client_, reinterpret_cast<char*>(out), static_cast<int>(cap), 0);
            if (n == 0 || (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK)) t.leave();
            return n > 0 ? static_cast<uint32_t>(n) : 0u;
        };
        at.take = [](void* self, const uint8_t* p, uint32_t n) {
            Terminal& t = *static_cast<Terminal*>(self);
            t.out_.insert(t.out_.end(), p, p + n);
        };
        at.room = [](void* self) { return kBuffer - static_cast<uint32_t>(static_cast<Terminal*>(self)->out_.size()); };
        side.mux.attach(Channel::At, at);
        return true;
    }

    void step() {
        if (client_ == INVALID_SOCKET) {
            client_ = accept(server_, nullptr, nullptr);
            if (client_ == INVALID_SOCKET) return;
            quiet(client_);
            std::printf("client in\n");
        }
        if (out_.empty() || paused()) return;
        const int n = send(client_, reinterpret_cast<const char*>(out_.data()), static_cast<int>(out_.size()), 0);
        if (n > 0) out_.erase(out_.begin(), out_.begin() + n);
    }

private:
    static constexpr uint32_t kBuffer = 4096;

    static bool serve(SOCKET& s, uint16_t port) {
        s                 = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a     = {};
        a.sin_family      = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port        = htons(port);
        if (bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) != 0 || listen(s, 1) != 0) return false;
        quiet(s);
        return true;
    }
    bool paused() {
        if (rts_ == INVALID_SOCKET) {
            rts_ = accept(rts_server_, nullptr, nullptr);
            if (rts_ == INVALID_SOCKET) return false;
            quiet(rts_);
        }
        char c;
        if (recv(rts_, &c, 1, 0) < 0 && WSAGetLastError() == WSAEWOULDBLOCK) return true;
        closesocket(rts_);
        rts_ = INVALID_SOCKET;
        return false;
    }
    static void quiet(SOCKET s) {
        u_long on = 1;
        ioctlsocket(s, FIONBIO, &on);
    }
    void leave() {
        closesocket(client_);
        client_ = INVALID_SOCKET;
        std::printf("client out\n");
    }

    SOCKET server_ = INVALID_SOCKET, client_ = INVALID_SOCKET;
    SOCKET rts_server_ = INVALID_SOCKET, rts_ = INVALID_SOCKET;
    std::vector<uint8_t> out_;
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("bridge_tool COMx [seconds]\nbridge_tool COMx at [port]\nbridge_tool COMx bt [seconds]\nbridge_tool COMx hid seconds [address "
                    "[random]]\nbridge_tool COMx forget address [random]\n");
        return 2;
    }
    const bool terminal  = argc > 2 && std::strcmp(argv[2], "at") == 0;
    const double seconds = argc > 2 ? std::atof(argv[2]) : 5.0;
    timeBeginPeriod(1); // без этого ожидание в 1 мс длится 16
    static Side s;
    if (!s.com.open(argv[1])) {
        std::printf("cannot open %s, error %lu\n", argv[1], GetLastError());
        return 1;
    }
    s.start();
    static Terminal at;
    const uint16_t port = static_cast<uint16_t>(argc > 3 ? std::atoi(argv[3]) : 2323);
    if (terminal && !at.start(s, port)) {
        std::printf("cannot listen on port %u\n", port);
        return 1;
    }
    const double begin = now_us();
    while (!s.mux.up() && now_us() - begin < 3e6) {
        s.step();
    }
    if (!s.mux.up()) {
        std::printf("no session: damaged frames %u, foreign protocol %u\n", s.mux.damaged(), s.mux.foreign());
        return 1;
    }
    std::printf("session in %.0f ms\n", (now_us() - begin) / 1e3);

    if (terminal) {
        std::printf("AT on 127.0.0.1:%u\n", port);
        std::fflush(stdout);
        for (uint32_t was = s.sessions;; was = s.sessions) {
            s.step();
            at.step();
            if (s.sessions != was) std::printf("session %u\n", s.sessions);
        }
    }

    if (argc > 2 && std::strcmp(argv[2], "bt") == 0) {
        BtScanAsk scan;
        scan.seconds = static_cast<uint8_t>(argc > 3 ? std::atoi(argv[3]) : 10);
        s.ask(scan);
        while (!s.scanned) {
            s.step();
        }
        return 0;
    }

    const bool forget = argc > 3 && std::strcmp(argv[2], "forget") == 0;
    if (forget || (argc > 3 && std::strcmp(argv[2], "hid") == 0)) {
        const int at = forget ? 3 : 4;
        s.ask(Ask::BtList);
        if (argc > at) {
            BtAddressAsk a;
            a.kind         = forget ? Ask::BtForget : Ask::BtConnect;
            a.address_kind = argc > at + 1 && std::strcmp(argv[at + 1], "random") == 0 ? 1 : 0;
            unsigned v[6]  = {};
            if (std::sscanf(argv[at], "%x:%x:%x:%x:%x:%x", &v[5], &v[4], &v[3], &v[2], &v[1], &v[0]) != 6) return 2;
            std::copy(v, v + 6, a.address);
            s.ask(a);
        }
        for (const double until = now_us() + (forget ? 1.0 : std::atof(argv[3])) * 1e6; now_us() < until;) {
            s.step();
        }
        // Промежутки между отчётами одного движения.
        std::vector<double> gaps;
        for (size_t i = 1; i < s.reports.size(); ++i) {
            if (s.reports[i] - s.reports[i - 1] < 100e3) gaps.push_back((s.reports[i] - s.reports[i - 1]) / 1e3);
        }
        std::sort(gaps.begin(), gaps.end());
        const size_t n = gaps.size();
        std::printf("reports %zu", s.reports.size());
        if (n != 0) std::printf(", gap: median %.2f, 90%% %.2f, 99%% %.2f, worst %.2f ms", gaps[n / 2], gaps[n * 9 / 10], gaps[n * 99 / 100], gaps[n - 1]);
        std::printf("\n");
        return 0;
    }

    s.ask(Ask::State);
    s.run(seconds);
    s.report("idle", -1);

    constexpr uint64_t kEndless = 1ull << 40;
    s.sink_limit                = kEndless;
    uint64_t was                = s.sunk;
    double t                    = s.run(seconds);
    s.report("PC -> module", static_cast<double>(s.sunk - was) / 1024 / t);
    s.sink_limit = s.sunk;
    s.run(0.3);

    SourceAsk source;
    source.bytes = 0x7fffffff;
    s.ask(source);
    was = s.got;
    t   = s.run(seconds);
    s.report("module -> PC", static_cast<double>(s.got - was) / 1024 / t);

    s.sink_limit = kEndless;
    was          = s.got + s.sunk;
    t            = s.run(seconds);
    s.report("both ways, sum", static_cast<double>(s.got + s.sunk - was) / 1024 / t);
    s.sink_limit = s.sunk;
    source.bytes = 1;
    s.ask(source);
    s.run(0.3);

    s.echo_limit = kEndless;
    was          = s.echo_got;
    t            = s.run(seconds);
    s.report("echo", static_cast<double>(s.echo_got - was) / 1024 / t);
    s.echo_limit = s.echo_sent;
    s.ask(Ask::State);
    s.run(0.3);

    const bool good = s.wrong == 0 && s.sessions == 1 && s.mux.damaged() <= 1 && s.echo_got == s.echo_sent;
    std::printf("wrong bytes %llu, sessions %u, damaged frames %u, echo lost %lld: %s\n", static_cast<unsigned long long>(s.wrong), s.sessions, s.mux.damaged(),
                static_cast<long long>(s.echo_sent - s.echo_got), good ? "OK" : "FAILED");
    return good ? 0 : 1;
}
