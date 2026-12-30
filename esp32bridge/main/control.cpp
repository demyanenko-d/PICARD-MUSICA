// SPDX-License-Identifier: MIT
#include "control.h"

#include <cstring>

#include "bench.h"
#include "esp_system.h"
#include "esp_timer.h"

namespace esp32bridge {

using namespace net::bridge;

namespace {

template <class T>
bool parse(const uint8_t* p, uint32_t n, T& message) {
    if (n != sizeof(T)) return false;
    std::memcpy(&message, p, n);
    return true;
}

} // namespace

void Control::start(Mux& mux, Bench& bench, Wifi& wifi, TaskHandle_t link) {
    mux_   = &mux;
    bench_ = &bench;
    wifi_  = &wifi;
    link_  = link;
    out_   = xMessageBufferCreate(kQueue);
    lock_  = xSemaphoreCreateMutex();
    Port port;
    port.self = this;
    port.pull = [](void* self, uint8_t* out, uint32_t cap) -> uint32_t { return xMessageBufferReceive(static_cast<Control*>(self)->out_, out, cap, 0); };
    port.take = [](void* self, const uint8_t* p, uint32_t n) { static_cast<Control*>(self)->take(p, n); };
    mux.attach(Channel::Ctrl, port);
    Wifi::Listener l;
    l.self      = this;
    l.joining   = [](void* self) { static_cast<Control*>(self)->tell_wifi(WifiLife::Connecting, 0); };
    l.joined    = [](void* self, uint32_t error) { static_cast<Control*>(self)->tell_wifi(error == 0 ? WifiLife::Online : WifiLife::Failed, error); };
    l.lost      = [](void* self) { static_cast<Control*>(self)->tell_wifi(WifiLife::Offline, 0); };
    l.scan_done = [](void* self) { static_cast<Control*>(self)->tell_networks(); };
    wifi.listen(Wifi::Client::Control, l);
    ble_.start(*this, mux, link);
}

void Control::send(const void* p, uint32_t n) {
    xSemaphoreTake(lock_, portMAX_DELAY);
    xMessageBufferSend(out_, p, n, 0);
    xSemaphoreGive(lock_);
    xTaskNotifyGive(link_);
}

void Control::tell_wifi(WifiLife life, uint32_t error) {
    const Station s = wifi_->station();
    WifiTell t;
    t.life    = life;
    t.error   = static_cast<WifiError>(error);
    t.rssi    = s.rssi;
    t.channel = s.channel;
    t.reason  = error != 0 ? wifi_->reason() : uint8_t{0};
    wifi_->target(t.ssid);
    std::memcpy(t.ip, s.ip, sizeof(t.ip));
    std::memcpy(t.gate, s.gate, sizeof(t.gate));
    std::memcpy(t.mask, s.mask, sizeof(t.mask));
    std::memcpy(t.mac, s.mac, sizeof(t.mac));
    tell(t);
}

void Control::tell_networks() {
    for (wifi_ap_record_t ap; wifi_->take(ap);) {
        WifiFoundTell f;
        f.locked  = ap.authmode != WIFI_AUTH_OPEN;
        f.rssi    = ap.rssi;
        f.channel = ap.primary;
        std::memcpy(f.ssid, ap.ssid, sizeof(f.ssid));
        tell(f);
    }
    tell(Tell::WifiScanned);
}

void Control::take(const uint8_t* p, uint32_t n) {
    if (n == 0) return;
    switch (static_cast<Ask>(p[0])) {
        case Ask::State: {
            StateTell s;
            s.uptime_ms    = static_cast<uint32_t>(esp_timer_get_time() / 1000);
            s.reset_reason = static_cast<uint32_t>(esp_reset_reason());
            s.damaged      = mux_->damaged();
            s.restarts     = mux_->restarts();
            s.heap         = esp_get_free_heap_size();
            s.heap_least   = esp_get_minimum_free_heap_size();
            tell(s);
            break;
        }
        case Ask::Source: {
            SourceAsk a;
            if (parse(p, n, a)) bench_->source(a.bytes);
            break;
        }
        case Ask::BtScan: {
            BtScanAsk a;
            if (parse(p, n, a)) ble_.ask(Ask::BtScan, a.seconds, nullptr);
            break;
        }
        case Ask::BtConnect:
        case Ask::BtDisconnect:
        case Ask::BtForget: {
            BtAddressAsk a;
            if (parse(p, n, a)) ble_.ask(a.kind, a.address_kind, a.address);
            break;
        }
        case Ask::BtList:
            ble_.ask(Ask::BtList, 0, nullptr);
            break;
        case Ask::WifiState:
            tell_wifi(wifi_->online() ? WifiLife::Online : wifi_->connecting() ? WifiLife::Connecting : WifiLife::Offline, 0);
            break;
        case Ask::WifiScan:
            if (!wifi_->scan(Wifi::Client::Control, nullptr)) tell(Tell::WifiScanned);
            break;
        case Ask::WifiJoin: {
            WifiJoinAsk a;
            if (!parse(p, n, a)) break;
            a.ssid[sizeof(a.ssid) - 1u] = a.pass[sizeof(a.pass) - 1u] = 0;
            wifi_->join(a.ssid, a.pass);
            break;
        }
    }
}

} // namespace esp32bridge
