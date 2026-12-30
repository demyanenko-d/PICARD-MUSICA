// SPDX-License-Identifier: MIT
#pragma once

// Сеть для AtModem на сокетах lwip и esp-tls. Всё, кроме событий, живёт в
// одной задаче: она зовёт poll, события других задач приходят очередью.
//
// На соединение - кусок в 1460 байт, прочитанный вперёд: по нему видно, есть
// ли данные и закрыта ли другая сторона. Дальше сокет не читается, пока
// кусок не заберут, и окно TCP закрывается.

#include <cstdint>

#include "at/at_modem.h"
#include "esp_tls.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "wifi.h"

namespace esp32bridge {

class SocketNet final : public AtNet {
public:
    void attach(Wifi& wifi); // до Wifi::start
    // События и состояние соединений; true - что-то произошло.
    bool poll(AtModem& modem);

    bool online() override { return wifi_->online(); }
    Station station() override { return wifi_->station(); }
    void scan(const char* ssid) override;
    void open(uint32_t link, LinkKind kind, const char* host, uint16_t port, uint16_t local, uint32_t follow) override;
    void close(uint32_t link) override;
    void aim(uint32_t link, const char* host, uint16_t port) override;
    uint32_t write(uint32_t link, const uint8_t* p, uint32_t n) override;
    uint32_t waiting(uint32_t link) override { return links_[link].have - links_[link].at; }
    uint32_t read(uint32_t link, uint8_t* out, uint32_t cap) override;
    void remote(uint32_t link, char (&ip)[16], uint16_t& port, uint16_t& local) override;
    void listen(uint16_t port) override;
    void resolve(const char* host) override;
    void ping(const char* host) override;
    void sync_time(const char* server) override;
    uint32_t time() override;

private:
    static constexpr uint32_t kAhead = 1460;

    enum class What : uint8_t { Joined, Lost, Scanned, Refused, Resolved, Pinged };
    struct Event {
        What what       = What::Lost;
        uint32_t ticket = 0; // запрос имени или ping
        uint32_t value  = 0; // код, адрес IPv4 (0 - нет) или мс
    };
    enum class Life : uint8_t { Free, Naming, Connecting, Greeting, Open, Over };
    enum class Need : uint8_t { None, Open, Aim, Tell, Ping };

    struct Link {
        Life life      = Life::Free;
        LinkKind kind  = LinkKind::Tcp;
        int fd         = -1;
        esp_tls_t* tls = nullptr;
        uint32_t ip = 0, since = 0;
        uint16_t port = 0, local = 0;
        uint32_t from_ip   = 0; // UDP: последний отправитель
        uint16_t from_port = 0, once_port = 0;
        uint32_t once_ip = 0; // UDP: адрес одной следующей отправки
        bool once        = false;
        bool naming      = false; // имя для once ещё ищется
        uint8_t follow   = 0;
        uint32_t have = 0, at = 0;
        char host[128] = {};
        uint8_t data[kAhead];
    };

    void post(What what, uint32_t ticket, uint32_t value);
    void event(const Event& e, AtModem& modem);
    void name(const char* host, Need need, uint32_t link);
    void connect(Link& l);
    bool step(uint32_t link, AtModem& modem);
    bool ahead(uint32_t link, AtModem& modem);
    bool accept(AtModem& modem);
    void send_ping(uint32_t ip);
    void release(Link& l);

    Wifi* wifi_           = nullptr;
    QueueHandle_t events_ = nullptr;
    Link links_[AtModem::kLinks];
    int server_        = -1;
    uint32_t ticket_   = 0; // последний запрос; ответы на прежние не нужны
    Need need_         = Need::None;
    uint32_t for_link_ = 0;
    bool scanning_     = false;
    char time_server_[64];
};

} // namespace esp32bridge
