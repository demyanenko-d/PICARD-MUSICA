// SPDX-License-Identifier: MIT
#pragma once

// Каналы моста ESP32-C3 поверх одного потока байт, одинаково на плате, в
// модуле и на ПК. Перед каждым кадром берётся старший канал, у которого
// есть что послать: отчёт HID ждёт не дольше уже отданных кадров, поэтому
// держать в очереди порта больше двух кадров нельзя.
//
// USB сам проверяет и повторяет пакеты, своих повторов нет. Сумма и номер
// кадра ловят переполнение и перезапуск стороны: сеанс тогда начинается
// заново, оба конца узнают об этом через Events::session.

#include <cstdint>

#include "net/bridge/frame.h"

namespace net::bridge {

inline constexpr uint8_t kProtocol = 1;

// По старшинству; у Net потоки равны и чередуются.
enum class Channel : uint8_t { Link, Hid, Ctrl, At, Net0, Net1, Net2, Net3 };
inline constexpr uint32_t kChannels = 8;

// Канал для моста. pull кладёт в out очередные данные: у потоков (At, Net) -
// сколько есть, у остальных - одно сообщение целиком; 0 - слать нечего.
// take отдаёт принятое. room - сколько байт потока сейчас помещается;
// только у потоков, буфер - от 1 КБ: предел прибавляется целыми кадрами.
struct Port {
    void* self                                                = nullptr;
    uint32_t (*pull)(void* self, uint8_t* out, uint32_t cap)  = nullptr;
    void (*take)(void* self, const uint8_t* data, uint32_t n) = nullptr;
    uint32_t (*room)(void* self)                              = nullptr;
};

struct Events {
    void* self = nullptr;
    // up - сеанс начат: каналы с нуля; иначе оборван, данные в пути пропали.
    void (*session)(void* self, bool up)     = nullptr;
    void (*pong)(void* self, uint32_t token) = nullptr;
};

class Mux {
public:
    // nonce - число этого запуска, не ноль и не как у прошлого: по нему
    // другая сторона видит перезапуск.
    void start(uint32_t nonce, const Events& events);
    void attach(Channel c, const Port& port) { ports_[static_cast<uint32_t>(c)] = port; }

    // Байты из порта.
    void receive(const uint8_t* p, uint32_t n);
    // Очередной кадр для порта в out (kFrameWire байт) или 0. Звать, когда
    // порт примет его целиком.
    uint32_t send(uint8_t* out, uint32_t now_us);

    void ping(uint32_t token) {
        ping_token_ = token;
        ping_       = true;
    }

    bool up() const { return up_; }
    // Протокол другой стороны, если он не наш; иначе 0.
    uint8_t foreign() const { return foreign_; }
    uint32_t restarts() const { return restarts_; }
    uint32_t damaged() const { return reader_.damaged(); }

private:
    enum class Say : uint8_t { Hello = 1, Credit, Ping, Pong };

    static bool stream(uint32_t c) { return c >= static_cast<uint32_t>(Channel::At); }
    void drop();
    void restart();
    void link(const uint8_t* p, uint32_t n);
    void hello(const uint8_t* p);
    uint32_t link_message(uint8_t* out, uint32_t now_us);
    bool credit(uint8_t* out);
    uint32_t frame(uint32_t channel, uint32_t n, uint8_t* out);

    Events events_;
    Port ports_[kChannels];
    FrameReader reader_;
    uint8_t raw_[kFrameRaw];
    // Байт потока с начала сеанса, по модулю 2^32.
    uint32_t sent_[kChannels]     = {};
    uint32_t may_send_[kChannels] = {}; // предел, названный другой стороной
    uint32_t taken_[kChannels]    = {};
    uint32_t promised_[kChannels] = {}; // предел, названный ей
    uint32_t nonce_               = 0;
    uint32_t peer_                = 0;
    uint32_t hello_at_            = 0;
    uint32_t ping_token_ = 0, pong_token_ = 0;
    uint32_t restarts_   = 0;
    uint8_t tx_number_   = 0;
    uint8_t rx_number_   = 0;
    uint8_t next_net_    = 0;
    uint8_t next_credit_ = 0;
    uint8_t foreign_     = 0;
    bool up_ = false, answer_ = false, waited_ = false;
    bool ping_ = false, pong_ = false;
};

} // namespace net::bridge
