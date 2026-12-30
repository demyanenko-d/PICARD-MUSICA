// SPDX-License-Identifier: MIT
#include "socket_net.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "lwip/dns.h"
#include "lwip/sockets.h"
#include "ping/ping_sock.h"

namespace esp32bridge {

namespace {

constexpr uint32_t kOpenMs = 15000, kPingMs = 3000;

uint32_t now_ms() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

sockaddr_in address(uint32_t ip, uint16_t port) {
    sockaddr_in a     = {};
    a.sin_family      = AF_INET;
    a.sin_addr.s_addr = ip;
    a.sin_port        = htons(port);
    return a;
}

void prepare(int fd) {
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
}

// Кусок команды CIPSEND уходит сразу, не дожидаясь подтверждения прошлого.
void no_delay(int fd) {
    const int on = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
}

bool later(int error) {
    return error == EAGAIN || error == EWOULDBLOCK || error == EINPROGRESS || error == ENOMEM || error == ENOBUFS;
}

} // namespace

void SocketNet::attach(Wifi& wifi) {
    wifi_   = &wifi;
    events_ = xQueueCreate(16, sizeof(Event));
    Wifi::Listener l;
    l.self   = this;
    l.joined = [](void* self, uint32_t code) {
        if (code == 0) static_cast<SocketNet*>(self)->post(What::Joined, 0, 0);
    };
    l.lost      = [](void* self) { static_cast<SocketNet*>(self)->post(What::Lost, 0, 0); };
    l.scan_done = [](void* self) { static_cast<SocketNet*>(self)->post(What::Scanned, 0, 0); };
    wifi.listen(Wifi::Client::At, l);
}

void SocketNet::post(What what, uint32_t ticket, uint32_t value) {
    const Event e{what, ticket, value};
    xQueueSend(events_, &e, portMAX_DELAY);
}

bool SocketNet::poll(AtModem& modem) {
    bool busy = false;
    for (Event e; xQueueReceive(events_, &e, 0) == pdTRUE;) {
        event(e, modem);
        busy = true;
    }
    if (scanning_) {
        // Список длиннее буфера ответов: по одной, пока есть место.
        wifi_ap_record_t ap;
        while (scanning_ && modem.scan_room()) {
            busy = true;
            if (!wifi_->take(ap)) {
                scanning_ = false;
                modem.scan_done(true);
                break;
            }
            char mac[18];
            std::snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3], ap.bssid[4], ap.bssid[5]);
            Heard h;
            h.ssid     = reinterpret_cast<const char*>(ap.ssid);
            h.mac      = mac;
            h.ecn      = static_cast<uint8_t>(ap.authmode);
            h.channel  = ap.primary;
            h.pairwise = static_cast<uint8_t>(ap.pairwise_cipher);
            h.group    = static_cast<uint8_t>(ap.group_cipher);
            h.bgn      = static_cast<uint8_t>(ap.phy_11b | ap.phy_11g << 1 | ap.phy_11n << 2);
            h.wps      = ap.wps != 0;
            h.rssi     = ap.rssi;
            modem.scanned(h);
        }
    }
    for (uint32_t i = 0; i < AtModem::kLinks; ++i) {
        busy |= step(i, modem);
    }
    if (server_ >= 0) busy |= accept(modem);
    return busy;
}

void SocketNet::event(const Event& e, AtModem& modem) {
    switch (e.what) {
        case What::Joined:
            return modem.joined();
        case What::Lost:
            return modem.lost();
        case What::Scanned:
            scanning_ = true;
            return;
        case What::Refused: // эфир занят
            return modem.scan_done(false);
        case What::Pinged:
            if (e.ticket == ticket_) modem.pinged(static_cast<int32_t>(e.value));
            return;
        case What::Resolved:
            break;
    }
    if (e.ticket != ticket_) return;
    const Need need = need_;
    need_           = Need::None;
    if (need == Need::Open) {
        Link& l = links_[for_link_];
        if (l.life != Life::Naming) return;
        l.ip = e.value;
        if (l.ip != 0) connect(l);
        if (l.life != Life::Naming) return;
        release(l);
        modem.opened(for_link_, false);
    } else if (need == Need::Aim) {
        links_[for_link_].once_ip = e.value;
        links_[for_link_].naming  = false;
    } else if (need == Need::Tell) {
        char ip[16];
        const esp_ip4_addr_t a = {e.value};
        modem.resolved(e.value != 0 ? esp_ip4addr_ntoa(&a, ip, sizeof(ip)) : nullptr);
    } else if (need == Need::Ping) {
        if (e.value == 0) return modem.pinged(-1);
        send_ping(e.value);
    }
}

void SocketNet::scan(const char* ssid) {
    if (!wifi_->scan(Wifi::Client::At, ssid)) post(What::Refused, 0, 0);
}

// Имена.

void SocketNet::name(const char* host, Need need, uint32_t link) {
    struct Query {
        SocketNet* net;
        const char* host;
    };
    static SocketNet* s_net;
    s_net     = this;
    need_     = need;
    for_link_ = link;
    ++ticket_;
    Query q{this, host};
    // Имя ищет задача lwip, ответ приходит из неё же.
    esp_netif_tcpip_exec(
        [](void* p) -> esp_err_t {
            Query& q              = *static_cast<Query*>(p);
            const uint32_t ticket = q.net->ticket_;
            ip_addr_t ip;
            const err_t r = dns_gethostbyname(
                q.host, &ip,
                [](const char*, const ip_addr_t* found, void* arg) {
                    s_net->post(What::Resolved, reinterpret_cast<uintptr_t>(arg), found != nullptr ? ip_2_ip4(found)->addr : 0u);
                },
                reinterpret_cast<void*>(static_cast<uintptr_t>(ticket)));
            if (r != ERR_INPROGRESS) q.net->post(What::Resolved, ticket, r == ERR_OK ? ip_2_ip4(&ip)->addr : 0u);
            return ESP_OK;
        },
        &q);
}

void SocketNet::resolve(const char* host) {
    name(host, Need::Tell, 0);
}

void SocketNet::ping(const char* host) {
    name(host, Need::Ping, 0);
}

void SocketNet::send_ping(uint32_t ip) {
    esp_ping_config_t c            = ESP_PING_DEFAULT_CONFIG();
    c.count                        = 1;
    c.timeout_ms                   = kPingMs;
    c.target_addr                  = {};
    c.target_addr.type             = IPADDR_TYPE_V4;
    ip_2_ip4(&c.target_addr)->addr = ip;
    esp_ping_callbacks_t cb        = {};
    cb.cb_args                     = this;
    cb.on_ping_end                 = [](esp_ping_handle_t h, void* self) {
        uint32_t got = 0, ms = 0;
        esp_ping_get_profile(h, ESP_PING_PROF_REPLY, &got, sizeof(got));
        esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &ms, sizeof(ms));
        SocketNet& net = *static_cast<SocketNet*>(self);
        net.post(What::Pinged, net.ticket_, got != 0 ? ms : static_cast<uint32_t>(-1));
        esp_ping_delete_session(h);
    };
    esp_ping_handle_t h = nullptr;
    if (esp_ping_new_session(&c, &cb, &h) != ESP_OK) return post(What::Pinged, ticket_, static_cast<uint32_t>(-1));
    esp_ping_start(h);
}

// Соединения.

void SocketNet::open(uint32_t link, LinkKind kind, const char* host, uint16_t port, uint16_t local, uint32_t follow) {
    Link& l = links_[link];
    release(l);
    l.life   = Life::Naming;
    l.kind   = kind;
    l.port   = port;
    l.local  = local;
    l.follow = static_cast<uint8_t>(follow);
    l.since  = now_ms();
    std::snprintf(l.host, sizeof(l.host), "%s", host);
    ip_addr_t none;
    if (kind == LinkKind::Udp && ipaddr_aton(host, &none) != 0 && ip_addr_isany(&none)) {
        l.ip = 0; // адрес придёт с CIPSEND или от первого отправителя
        connect(l);
        if (l.life != Life::Naming) return;
    }
    name(l.host, Need::Open, link);
}

void SocketNet::aim(uint32_t link, const char* host, uint16_t port) {
    Link& l     = links_[link];
    l.once      = true;
    l.naming    = true;
    l.once_port = port;
    std::snprintf(l.host, sizeof(l.host), "%s", host);
    name(l.host, Need::Aim, link);
}

// Остаётся Naming - не вышло.
void SocketNet::connect(Link& l) {
    if (l.kind == LinkKind::Ssl) {
        l.tls = esp_tls_init();
        if (l.tls != nullptr) l.life = Life::Greeting;
        return;
    }
    l.fd = socket(AF_INET, l.kind == LinkKind::Udp ? SOCK_DGRAM : SOCK_STREAM, 0);
    if (l.fd < 0) return;
    prepare(l.fd);
    if (l.kind == LinkKind::Udp) {
        const sockaddr_in a = address(INADDR_ANY, l.local);
        if (bind(l.fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0) l.life = Life::Connecting;
        return;
    }
    no_delay(l.fd);
    const sockaddr_in a = address(l.ip, l.port);
    if (::connect(l.fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0 || errno == EINPROGRESS) l.life = Life::Connecting;
}

bool SocketNet::step(uint32_t link, AtModem& modem) {
    Link& l = links_[link];
    if (l.life == Life::Open) return ahead(link, modem);
    if (l.life != Life::Naming && l.life != Life::Connecting && l.life != Life::Greeting) return false;
    int state = now_ms() - l.since > kOpenMs ? -1 : 0; // 1 - открыто
    if (state == 0 && l.life == Life::Connecting) {
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(l.fd, &ready);
        timeval none = {};
        if (l.kind == LinkKind::Udp) {
            state = 1;
        } else if (select(l.fd + 1, nullptr, &ready, nullptr, &none) > 0) {
            int error   = 0;
            socklen_t n = sizeof(error);
            getsockopt(l.fd, SOL_SOCKET, SO_ERROR, &error, &n);
            state = error == 0 ? 1 : -1;
        }
    } else if (state == 0 && l.life == Life::Greeting) {
        // Адрес уже найден; имя нужно серверу, чтобы выбрать сертификат.
        char ip[16];
        const esp_ip4_addr_t a = {l.ip};
        esp_ip4addr_ntoa(&a, ip, sizeof(ip));
        esp_tls_cfg_t c = {};
        c.non_block     = true;
        c.common_name   = l.host;
        c.timeout_ms    = kOpenMs;
        state           = esp_tls_conn_new_async(ip, static_cast<int>(std::strlen(ip)), l.port, &c, l.tls);
        if (state == 1) {
            esp_tls_get_conn_sockfd(l.tls, &l.fd);
            no_delay(l.fd);
        }
    }
    if (state == 0) return false;
    if (state > 0) {
        l.life = Life::Open;
    } else {
        release(l);
    }
    modem.opened(link, state > 0);
    return true;
}

// Прочитать вперёд, если прошлое забрали.
bool SocketNet::ahead(uint32_t link, AtModem& modem) {
    Link& l = links_[link];
    if (l.at != l.have) return false;
    int n = 0;
    if (l.kind == LinkKind::Ssl) {
        n = static_cast<int>(esp_tls_conn_read(l.tls, l.data, kAhead));
        if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) return false;
    } else if (l.kind == LinkKind::Udp) {
        sockaddr_in from = {};
        socklen_t bytes  = sizeof(from);
        n                = recvfrom(l.fd, l.data, kAhead, 0, reinterpret_cast<sockaddr*>(&from), &bytes);
        if (n <= 0) return false; // ошибка UDP (порта нет) соединения не закрывает
        l.from_ip   = from.sin_addr.s_addr;
        l.from_port = ntohs(from.sin_port);
        if (l.follow != 0) {
            l.ip   = l.from_ip;
            l.port = l.from_port;
            if (l.follow == 1) l.follow = 0;
        }
    } else {
        n = recv(l.fd, l.data, kAhead, 0);
        if (n < 0 && later(errno)) return false;
    }
    l.at   = 0;
    l.have = n > 0 ? static_cast<uint32_t>(n) : 0u;
    if (n > 0) return true;
    l.life = Life::Over;
    modem.closed(link);
    return true;
}

void SocketNet::release(Link& l) {
    if (l.tls != nullptr) {
        esp_tls_conn_destroy(l.tls);
    } else if (l.fd >= 0) {
        ::close(l.fd);
    }
    l.life = Life::Free;
    l.tls  = nullptr;
    l.fd   = -1;
    l.have = l.at = 0;
    l.from_ip = l.from_port = 0;
    l.once = l.naming = false;
}

void SocketNet::close(uint32_t link) {
    release(links_[link]);
}

uint32_t SocketNet::write(uint32_t link, const uint8_t* p, uint32_t n) {
    Link& l = links_[link];
    if (l.life != Life::Open) return 0;
    int sent = 0;
    if (l.kind == LinkKind::Ssl) {
        sent = static_cast<int>(esp_tls_conn_write(l.tls, p, n));
    } else if (l.kind == LinkKind::Udp) {
        if (l.naming) return 0;
        const sockaddr_in a = l.once ? address(l.once_ip, l.once_port) : address(l.ip, l.port);
        l.once              = false;
        if (a.sin_addr.s_addr == 0) return n; // адреса нет
        sent = sendto(l.fd, p, n, 0, reinterpret_cast<const sockaddr*>(&a), sizeof(a));
        if (sent < 0 && !later(errno)) return n; // дейтаграмма потеряна
    } else {
        sent = send(l.fd, p, n, 0);
    }
    return sent > 0 ? static_cast<uint32_t>(sent) : 0u; // обрыв увидит ahead
}

uint32_t SocketNet::read(uint32_t link, uint8_t* out, uint32_t cap) {
    Link& l    = links_[link];
    uint32_t n = l.have - l.at;
    if (n > cap) n = cap;
    std::memcpy(out, l.data + l.at, n);
    l.at += n;
    return n;
}

void SocketNet::remote(uint32_t link, char (&ip)[16], uint16_t& port, uint16_t& local) {
    const Link& l          = links_[link];
    const bool heard       = l.from_port != 0;
    const esp_ip4_addr_t a = {heard ? l.from_ip : l.ip};
    esp_ip4addr_ntoa(&a, ip, sizeof(ip));
    port             = heard ? l.from_port : l.port;
    sockaddr_in mine = {};
    socklen_t n      = sizeof(mine);
    const bool known = l.fd >= 0 && getsockname(l.fd, reinterpret_cast<sockaddr*>(&mine), &n) == 0;
    local            = known ? ntohs(mine.sin_port) : l.local;
}

// Время.

void SocketNet::sync_time(const char* server) {
    if (esp_sntp_enabled()) esp_sntp_stop();
    std::snprintf(time_server_, sizeof(time_server_), "%s", server);
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, time_server_);
    esp_sntp_init();
}

uint32_t SocketNet::time() {
    const std::time_t t = std::time(nullptr);
    return t > 1700000000 ? static_cast<uint32_t>(t) : 0u; // до сверки часы идут от нуля
}

// Сервер.

void SocketNet::listen(uint16_t port) {
    if (server_ >= 0) ::close(server_);
    server_ = -1;
    if (port == 0) return;
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return;
    const int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    prepare(fd);
    const sockaddr_in a = address(INADDR_ANY, port);
    if (bind(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0 && ::listen(fd, 2) == 0) {
        server_ = fd;
    } else {
        ::close(fd);
    }
}

bool SocketNet::accept(AtModem& modem) {
    sockaddr_in from = {};
    socklen_t n      = sizeof(from);
    const int fd     = ::accept(server_, reinterpret_cast<sockaddr*>(&from), &n);
    if (fd < 0) return false;
    const int32_t link = modem.accepted();
    if (link < 0) {
        ::close(fd);
        return true;
    }
    Link& l = links_[link];
    release(l);
    prepare(fd);
    no_delay(fd);
    l.fd   = fd;
    l.kind = LinkKind::Tcp;
    l.ip   = from.sin_addr.s_addr;
    l.port = ntohs(from.sin_port);
    l.life = Life::Open;
    return true;
}

} // namespace esp32bridge
