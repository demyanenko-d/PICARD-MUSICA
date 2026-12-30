// SPDX-License-Identifier: MIT
// Помощник окна bridge_bt.cs: говорит с мостом ESP32-C3 и пересказывает строками,
// поля через табуляцию.
//   bridge_bt_link COM5
// Просьбы (stdin): scan секунды | connect адрес вид | disconnect ... | forget ...
//   wifiscan | wifijoin<TAB>сеть<TAB>пароль, пустая сеть - забыть
// Вид адреса: 0 - постоянный, 1 - случайный.
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>
// После windows.h.
#include <timeapi.h>

#include "devices/hid/report_map.h"
#include "net/bridge/control.h"
#include "net/bridge/mux.h"

#include "bridge_com.h"

namespace {

using namespace bridge_pc;
using namespace net::bridge;
using namespace devices::hid;

constexpr double kReportsUs = 50e3; // отчёты показывать не чаще

std::string address_text(const uint8_t* a) {
    char s[18];
    std::snprintf(s, sizeof(s), "%02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
    return s;
}

// Подключённое устройство: карта отчётов и последний отчёт.
struct Live {
    std::vector<uint8_t> descriptor, last;
    ReportMap map;
    bool mapped = false, news = false;
    uint32_t count = 0, count_was = 0, rate = 0;
    int32_t x = 0, y = 0, wheel = 0; // пройдено мышью
};

class Link {
public:
    bool open(const char* port) {
        if (!com_.open(port)) return false;
        Events e;
        e.self    = this;
        e.session = [](void* self, bool up) {
            std::printf("link\t%s\n", up ? "up" : "down");
            if (!up) return;
            static_cast<Link*>(self)->ask(Ask::BtList);
            static_cast<Link*>(self)->ask(Ask::WifiState);
        };
        mux_.start(static_cast<uint32_t>(static_cast<uint64_t>(now_us())) | 1u, e);
        Port ctrl;
        ctrl.self = this;
        ctrl.pull = [](void* self, uint8_t* out, uint32_t) {
            auto& asks = static_cast<Link*>(self)->asks_;
            if (asks.empty()) return uint32_t{0};
            const uint32_t n = static_cast<uint32_t>(asks.front().size());
            std::copy_n(asks.front().data(), n, out);
            asks.pop_front();
            return n;
        };
        ctrl.take = [](void* self, const uint8_t* p, uint32_t n) { static_cast<Link*>(self)->told(p, n); };
        mux_.attach(Channel::Ctrl, ctrl);
        Port hid;
        hid.self = this;
        hid.take = [](void* self, const uint8_t* p, uint32_t n) { static_cast<Link*>(self)->report(p, n); };
        mux_.attach(Channel::Hid, hid);
        return true;
    }

    void step() {
        uint8_t frame[kFrameWire];
        while (com_.idle()) {
            const uint32_t n = mux_.send(frame, static_cast<uint32_t>(static_cast<uint64_t>(now_us())));
            if (n == 0) break;
            com_.write(frame, n);
        }
        const uint8_t* p = nullptr;
        const uint32_t n = com_.read(p, 1);
        if (n != 0) mux_.receive(p, n);
        show_reports();
        std::fflush(stdout);
    }

    void command(const std::string& line) {
        char word[16] = {}, address[24] = {};
        unsigned v = 0, a[6] = {};
        if (line == "wifiscan") return ask(Ask::WifiScan);
        if (line.rfind("wifijoin\t", 0) == 0) return join(line.substr(9));
        if (std::sscanf(line.c_str(), "scan %u", &v) == 1) {
            BtScanAsk scan;
            scan.seconds = static_cast<uint8_t>(v < 255 ? v : 255);
            ask(scan);
            return;
        }
        if (std::sscanf(line.c_str(), "%15s %23s %u", word, address, &v) != 3) return;
        if (std::sscanf(address, "%x:%x:%x:%x:%x:%x", &a[5], &a[4], &a[3], &a[2], &a[1], &a[0]) != 6) return;
        BtAddressAsk who;
        who.kind         = std::strcmp(word, "connect") == 0 ? Ask::BtConnect : std::strcmp(word, "forget") == 0 ? Ask::BtForget : Ask::BtDisconnect;
        who.address_kind = static_cast<uint8_t>(v);
        std::copy(a, a + 6, who.address);
        ask(who);
    }

private:
    template <class T>
    void ask(const T& message) {
        const uint8_t* const p = reinterpret_cast<const uint8_t*>(&message);
        asks_.emplace_back(p, p + sizeof(message));
    }

    void join(const std::string& s) {
        const size_t tab       = s.find('\t');
        const std::string ssid = s.substr(0, tab), pass = tab == std::string::npos ? "" : s.substr(tab + 1);
        WifiJoinAsk j;
        if (ssid.size() >= sizeof(j.ssid) || pass.size() >= sizeof(j.pass)) {
            std::printf("error\tnetwork name or password is too long\n");
            return;
        }
        std::copy(ssid.begin(), ssid.end(), j.ssid);
        std::copy(pass.begin(), pass.end(), j.pass);
        ask(j);
    }

    void told(const uint8_t* p, uint32_t n) {
        const Tell kind = n != 0 ? static_cast<Tell>(p[0]) : Tell{};
        if (kind == Tell::BtFound && n == sizeof(BtFoundTell)) {
            BtFoundTell b;
            std::memcpy(&b, p, n);
            std::printf("seen\t%s\t%u\t%d\t%u\t%u\t%u\t%.31s\n", address_text(b.address).c_str(), b.address_kind, b.rssi, b.paired ? 1u : 0u, b.hid ? 1u : 0u,
                        b.appearance, b.name);
        } else if (kind == Tell::BtScanned) {
            std::printf("scan\toff\n");
        } else if (kind == Tell::BtState && n == sizeof(BtStateTell)) {
            BtStateTell t;
            std::memcpy(&t, p, n);
            state(t);
        } else if (kind == Tell::BtDevice && n == sizeof(BtDeviceTell) && p[1] < kBtDevices) {
            BtDeviceTell t;
            std::memcpy(&t, p, n);
            live_[p[1]] = Live();
            std::printf("device\t%u\t%04x\t%04x\t%04x\t%u\t%.32s\n", t.device, t.vid, t.pid, t.version, t.bytes, t.name);
        } else if (kind == Tell::BtDescriptor && n > BtDescriptorTell::kHead && p[1] < kBtDevices) {
            live_[p[1]].descriptor.insert(live_[p[1]].descriptor.end(), p + BtDescriptorTell::kHead, p + n);
        } else if (kind == Tell::Wifi && n == sizeof(WifiTell)) {
            WifiTell t;
            std::memcpy(&t, p, n);
            std::printf("wifi\t%u\t%u\t%d\t%u\t%.32s\t%.15s\t%.15s\t%.15s\t%.17s\t%u\n", static_cast<unsigned>(t.life), static_cast<unsigned>(t.error), t.rssi,
                        t.channel, t.ssid, t.ip, t.gate, t.mask, t.mac, t.reason);
        } else if (kind == Tell::WifiFound && n == sizeof(WifiFoundTell)) {
            WifiFoundTell t;
            std::memcpy(&t, p, n);
            std::printf("net\t%u\t%d\t%u\t%.32s\n", t.locked ? 1u : 0u, t.rssi, t.channel, t.ssid);
        } else if (kind == Tell::WifiScanned) {
            std::printf("nets\tend\n");
        }
    }

    void state(const BtStateTell& t) {
        static const char* const kLife[] = {"connecting", "ready", "lost", "failed"};
        const uint32_t life              = static_cast<uint32_t>(t.life);
        if (life >= 4 || t.device >= kBtDevices) return;
        Live& d = live_[t.device];
        if (t.life == BtLife::Ready && !d.mapped) d.mapped = report_map_build(d.descriptor.data(), static_cast<uint16_t>(d.descriptor.size()), d.map);
        std::printf("state\t%u\t%s\t%u\t%s\t%u\t%.2f\t%u\n", t.device, address_text(t.address).c_str(), t.address_kind, kLife[life], t.error, t.interval * 1.25,
                    t.latency);
    }

    void report(const uint8_t* p, uint32_t n) {
        if (n < 2 || p[0] >= kBtDevices) return;
        Live& d = live_[p[0]];
        d.last.assign(p + 1, p + n);
        d.news = true;
        ++d.count;
        const uint16_t bytes = static_cast<uint16_t>(d.last.size());
        int32_t v            = 0;
        if (report_field_read(d.map.field(Axis::X), d.last.data(), bytes, v)) d.x += v;
        if (report_field_read(d.map.field(Axis::Y), d.last.data(), bytes, v)) d.y += v;
        if (report_field_read(d.map.field(Axis::Wheel), d.last.data(), bytes, v)) d.wheel += v;
    }

    void show_reports() {
        const double now  = now_us();
        const bool second = now - second_ >= 1e6;
        if (second) second_ = now;
        if (!second && now - shown_ < kReportsUs) return;
        shown_ = now;
        for (uint32_t i = 0; i < kBtDevices; ++i) {
            Live& d = live_[i];
            if (second) {
                const uint32_t rate  = d.count - d.count_was;
                d.news              |= rate != d.rate;
                d.rate               = rate;
                d.count_was          = d.count;
            }
            if (!d.news) continue;
            d.news = false;
            std::printf("report\t%u\t%u\t%u\t", i, d.count, d.rate);
            for (const uint8_t b : d.last) {
                std::printf("%02x ", b);
            }
            std::printf("\t%s\n", meaning(d).c_str());
        }
    }

    static std::string meaning(const Live& d) {
        if (!d.mapped) return "descriptor not understood";
        const uint16_t n = static_cast<uint16_t>(d.last.size());
        std::string s;
        if (d.map.has_axes()) s = "x " + std::to_string(d.x) + "  y " + std::to_string(d.y) + "  wheel " + std::to_string(d.wheel) + "  ";
        for (uint8_t i = 0; i < d.map.button_count; ++i) {
            if (report_button_read(d.map.button[i], d.last.data(), n)) s += "button " + std::to_string(i + 1u) + "  ";
        }
        const auto key = [&s](uint8_t code) {
            char text[12];
            std::snprintf(text, sizeof(text), "key %02x  ", code);
            s += text;
        };
        for (uint8_t i = 0; i < d.map.keyboard.modifier_count; ++i) {
            if (report_button_read(d.map.keyboard.modifier[i], d.last.data(), n)) key(d.map.keyboard.modifier_usage[i]);
        }
        for (uint8_t i = 0; i < d.map.keyboard.slot_count; ++i) {
            uint8_t code = 0;
            if (report_key_read(d.map.keyboard, i, d.last.data(), n, code) && code != 0) key(code);
        }
        return s;
    }

    Com com_;
    Mux mux_;
    std::deque<std::vector<uint8_t>> asks_;
    Live live_[kBtDevices];
    double second_ = 0, shown_ = 0;
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("bridge_bt_link COMx - helper of bridge_bt.exe\n");
        return 2;
    }
    timeBeginPeriod(1);
    static Link link;
    if (!link.open(argv[1])) {
        std::printf("error\tcannot open %s, code %lu\n", argv[1], GetLastError());
        return 1;
    }
    static std::mutex lock;
    static std::vector<std::string> lines;
    static std::atomic<bool> run{true};
    std::thread([] {
        for (std::string line; std::getline(std::cin, line);) {
            const std::lock_guard<std::mutex> hold(lock);
            lines.push_back(line);
        }
        run = false; // окно закрыто
    }).detach();
    while (run) {
        link.step();
        const std::lock_guard<std::mutex> hold(lock);
        for (const std::string& line : lines) {
            link.command(line);
        }
        lines.clear();
    }
    // Просьба, ушедшая последней, должна дойти.
    for (const double until = now_us() + 100e3; now_us() < until;) {
        link.step();
    }
    return 0;
}
