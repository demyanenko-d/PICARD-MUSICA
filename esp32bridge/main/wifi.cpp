// SPDX-License-Identifier: MIT
#include "wifi.h"

#include <cstdio>
#include <cstring>

#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "net/bridge/control.h"
#include "nvs.h"

namespace esp32bridge {

namespace {

ESP_EVENT_DEFINE_BASE(kBridgeWifi);
enum : int32_t { kAsk, kTimer };

constexpr uint32_t kJoinMs  = 20000; // дольше подключение не ждут
constexpr uint32_t kRetryMs = 3000;
constexpr char kStore[]     = "wifi";

net::bridge::WifiError error_of(uint32_t reason) {
    using net::bridge::WifiError;
    switch (reason) {
        case WIFI_REASON_AUTH_EXPIRE:
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_AUTH_FAIL:
        case WIFI_REASON_HANDSHAKE_TIMEOUT:
            return WifiError::Password;
        case WIFI_REASON_NO_AP_FOUND:
        case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
        case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
            return WifiError::NoNetwork;
        default:
            return WifiError::Other;
    }
}

void copy(char* to, size_t cap, const char* from) {
    std::snprintf(to, cap, "%s", from);
}

} // namespace

bool Wifi::Net::operator==(const Net& other) const {
    return std::strcmp(ssid, other.ssid) == 0 && std::strcmp(pass, other.pass) == 0;
}

void Wifi::start() {
    load();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));

    esp_timer_create_args_t t = {};
    t.callback                = [](void*) { esp_event_post(kBridgeWifi, kTimer, nullptr, 0, 0); };
    ESP_ERROR_CHECK(esp_timer_create(&t, &timer_));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, this));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, this));
    ESP_ERROR_CHECK(esp_event_handler_register(kBridgeWifi, ESP_EVENT_ANY_ID, on_event, this));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    // Радио общее с Bluetooth: без сна ESP-IDF вместе их не пускает.
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_MIN_MODEM));
}

void Wifi::join(const char* ssid, const char* pass) {
    Net net;
    copy(net.ssid, sizeof(net.ssid), ssid);
    copy(net.pass, sizeof(net.pass), pass);
    esp_event_post(kBridgeWifi, kAsk, &net, sizeof(net), portMAX_DELAY);
}

bool Wifi::scan(Client client, const char* ssid) {
    Client none = Client::None;
    if (!scanner_.compare_exchange_strong(none, client)) return false;
    wifi_scan_config_t c = {};
    uint8_t name[33]     = {};
    if (ssid != nullptr) {
        copy(reinterpret_cast<char*>(name), sizeof(name), ssid);
        c.ssid = name;
    }
    if (esp_wifi_scan_start(&c, false) == ESP_OK) return true;
    scanner_.store(Client::None);
    return false;
}

bool Wifi::take(wifi_ap_record_t& ap) {
    if (esp_wifi_scan_get_ap_record(&ap) == ESP_OK) return true;
    scanner_.store(Client::None);
    return false;
}

void Wifi::tell_joined(uint32_t code) {
    for (const Listener& l : listeners_) {
        l.joined(l.self, code);
    }
}

void Wifi::target(char (&ssid)[33]) const {
    copy(ssid, sizeof(ssid), now_.ssid);
}

Station Wifi::station() const {
    Station s;
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    std::snprintf(s.mac, sizeof(s.mac), MACSTR, MAC2STR(mac));
    wifi_ap_record_t ap = {};
    if (!online() || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return s;
    copy(s.ssid, sizeof(s.ssid), reinterpret_cast<const char*>(ap.ssid));
    std::snprintf(s.bssid, sizeof(s.bssid), MACSTR, MAC2STR(ap.bssid));
    s.channel              = ap.primary;
    s.rssi                 = ap.rssi;
    esp_netif_ip_info_t ip = {};
    esp_netif_dns_info_t d = {};
    esp_netif_t* const net = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_get_ip_info(net, &ip);
    esp_netif_get_dns_info(net, ESP_NETIF_DNS_MAIN, &d);
    esp_ip4addr_ntoa(&d.ip.u_addr.ip4, s.dns, sizeof(s.dns));
    esp_ip4addr_ntoa(&ip.ip, s.ip, sizeof(s.ip));
    esp_ip4addr_ntoa(&ip.gw, s.gate, sizeof(s.gate));
    esp_ip4addr_ntoa(&ip.netmask, s.mask, sizeof(s.mask));
    return s;
}

// Дальше - задача событий.

void Wifi::on_event(void* self, esp_event_base_t base, int32_t id, void* data) {
    Wifi& w = *static_cast<Wifi*>(self);
    if (base == IP_EVENT) return w.connected();
    if (base == kBridgeWifi) return id == kAsk ? w.asked(*static_cast<const Net*>(data)) : w.timer();
    if (id == WIFI_EVENT_STA_START && w.saved_.ssid[0] != 0) w.connect(w.saved_);
    if (id == WIFI_EVENT_STA_DISCONNECTED) w.disconnected(static_cast<const wifi_event_sta_disconnected_t*>(data)->reason);
    if (id != WIFI_EVENT_SCAN_DONE) return;
    const Client scanner = w.scanner_.load();
    if (scanner == Client::None) return static_cast<void>(esp_wifi_clear_ap_list());
    const Listener& l = w.listeners_[static_cast<uint32_t>(scanner)];
    l.scan_done(l.self);
}

void Wifi::asked(const Net& net) {
    const bool forget = net.ssid[0] == 0;
    if (state_ == State::Online && net == now_) return tell_joined(0);
    if (forget) {
        now_ = net;
        save();
    }
    answer_ = !forget;
    if (state_ == State::Idle) {
        if (!forget) connect(net);
        return;
    }
    next_      = net;
    switching_ = true;
    esp_wifi_disconnect();
}

void Wifi::connect(const Net& net) {
    now_   = net;
    state_ = State::Connecting;
    connecting_.store(true);
    timed_out_ = false;
    for (const Listener& l : listeners_) {
        if (l.joining != nullptr) l.joining(l.self);
    }

    wifi_config_t c = {};
    std::memcpy(c.sta.ssid, now_.ssid, sizeof(c.sta.ssid));
    std::memcpy(c.sta.password, now_.pass, sizeof(c.sta.password));
    // Сетей с одним именем бывает несколько: брать сильную.
    c.sta.scan_method        = WIFI_ALL_CHANNEL_SCAN;
    c.sta.sort_method        = WIFI_CONNECT_AP_BY_SIGNAL;
    c.sta.threshold.authmode = now_.pass[0] != 0 ? WIFI_AUTH_WEP : WIFI_AUTH_OPEN;
    c.sta.pmf_cfg.capable    = true;
    c.sta.sae_pwe_h2e        = WPA3_SAE_PWE_BOTH;
    c.sta.failure_retry_cnt  = 2;
    arm(kJoinMs);
    if (esp_wifi_set_config(WIFI_IF_STA, &c) != ESP_OK || esp_wifi_connect() != ESP_OK) disconnected(WIFI_REASON_CONNECTION_FAIL);
}

void Wifi::connected() {
    if (state_ != State::Connecting || switching_) return;
    esp_timer_stop(timer_);
    state_  = State::Online;
    answer_ = false;
    if (!(now_ == saved_)) save();
    online_.store(true);
    connecting_.store(false);
    tell_joined(0);
}

void Wifi::disconnected(uint32_t reason) {
    const bool was = online_.exchange(false);
    state_         = State::Idle;
    reason_.store(static_cast<uint8_t>(reason));
    esp_timer_stop(timer_);
    connecting_.store(false);
    for (const Listener& l : listeners_) {
        if (was) l.lost(l.self);
    }
    if (switching_) {
        switching_ = false;
        if (next_.ssid[0] != 0) connect(next_);
        return;
    }
    if (answer_) {
        answer_ = false;
        tell_joined(static_cast<uint32_t>(timed_out_ ? net::bridge::WifiError::Timeout : error_of(reason)));
    }
    arm(kRetryMs);
}

void Wifi::timer() {
    if (state_ == State::Connecting) {
        timed_out_ = true;
        esp_wifi_disconnect();
        return;
    }
    if (state_ == State::Idle && saved_.ssid[0] != 0) connect(saved_);
}

void Wifi::arm(uint32_t ms) {
    esp_timer_stop(timer_);
    esp_timer_start_once(timer_, uint64_t{ms} * 1000u);
}

void Wifi::load() {
    nvs_handle_t h;
    if (nvs_open(kStore, NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof(saved_);
    if (nvs_get_blob(h, "net", &saved_, &n) != ESP_OK || n != sizeof(saved_)) saved_ = Net();
    nvs_close(h);
}

void Wifi::save() {
    saved_ = now_;
    nvs_handle_t h;
    if (nvs_open(kStore, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "net", &saved_, sizeof(saved_));
    nvs_commit(h);
    nvs_close(h);
}

} // namespace esp32bridge
