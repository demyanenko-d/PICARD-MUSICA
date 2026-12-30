// SPDX-License-Identifier: MIT
#pragma once

// Сеть для виртуального ESP8266 (at_modem.h): её даёт прошивка модуля, в
// тестах - заглушка. Вызовы не ждут: итог приходит в AtModem событием.

#include <cstdint>

namespace esp32bridge {

enum class LinkKind : uint8_t { Tcp, Udp, Ssl };

struct Station {
    char ssid[33]   = {};
    char ip[16]     = "0.0.0.0";
    char gate[16]   = "0.0.0.0";
    char mask[16]   = "0.0.0.0";
    char mac[18]    = "00:00:00:00:00:00";
    char bssid[18]  = "00:00:00:00:00:00";
    uint8_t channel = 0;
    int8_t rssi     = 0;
    char dns[16]    = "0.0.0.0";
};

// Сеть в эфире; коды шифров - как в ESP-IDF и в +CWLAP.
struct Heard {
    const char* ssid = "";
    const char* mac  = "";
    uint8_t ecn = 0, channel = 0, pairwise = 0, group = 0;
    uint8_t bgn = 0; // биты: b, g, n
    bool wps    = false;
    int8_t rssi = 0;
};

class AtNet {
public:
    virtual ~AtNet() = default;

    virtual bool online()               = 0; // сеть Wi-Fi есть, адрес получен
    virtual Station station()           = 0;
    virtual void scan(const char* ssid) = 0; // AtModem::scanned, scan_done; nullptr - все

    // AtModem::opened. Для UDP: local - порт на этой стороне, 0 - любой;
    // follow - сменить адрес на отправителя: 0 - нет, 1 - один раз, 2 - всегда.
    virtual void open(uint32_t link, LinkKind kind, const char* host, uint16_t port, uint16_t local, uint32_t follow) = 0;
    virtual void close(uint32_t link)                                                                                 = 0;
    // Следующая отправка UDP - по этому адресу; пока имя ищется, write берёт 0.
    virtual void aim(uint32_t link, const char* host, uint16_t port) = 0;
    // Сколько байт взято; 0 - буфер отправки полон.
    virtual uint32_t write(uint32_t link, const uint8_t* p, uint32_t n) = 0;
    // Непрочитанное держит сеть: окно TCP закрывается, сервер ждёт.
    virtual uint32_t waiting(uint32_t link)                                             = 0;
    virtual uint32_t read(uint32_t link, uint8_t* out, uint32_t cap)                    = 0;
    virtual void remote(uint32_t link, char (&ip)[16], uint16_t& port, uint16_t& local) = 0;
    virtual void listen(uint16_t port)                                                  = 0; // AtModem::accepted; 0 - перестать

    virtual void resolve(const char* host) = 0; // AtModem::resolved
    virtual void ping(const char* host)    = 0; // AtModem::pinged

    virtual void sync_time(const char* server) = 0;
    virtual uint32_t time()                    = 0; // секунд с 1970 года, 0 - неизвестно
};

} // namespace esp32bridge
