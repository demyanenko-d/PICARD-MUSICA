// SPDX-License-Identifier: MIT
#pragma once

// Сеть Wi-Fi модуля, одна на всех: на плату и на программы за виртуальным
// ESP8266. Меняет её только хост по каналу Ctrl. Имя и пароль сохраняются,
// когда к сети удалось подключиться; неудачная попытка возвращает прежнюю. Всё состояние меняет задача
// событий ESP-IDF, чужие задачи только просят.

#include <atomic>
#include <cstdint>

#include "at/at_net.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_wifi_types.h"

namespace esp32bridge {

class Wifi {
public:
    enum class Client : uint8_t { At, Control, None };

    // Вызываются из задачи событий.
    struct Listener {
        void* self                                = nullptr;
        void (*joining)(void* self)               = nullptr; // можно не задавать
        void (*joined)(void* self, uint32_t code) = nullptr; // 0 - в сети, иначе net::bridge::WifiError
        void (*lost)(void* self)                  = nullptr;
        void (*scan_done)(void* self)             = nullptr;
    };

    void listen(Client client, const Listener& listener) { listeners_[static_cast<uint32_t>(client)] = listener; }
    void start(); // после listen; NVS уже открыта

    bool online() const { return online_.load(); }
    bool connecting() const { return connecting_.load(); }
    Station station() const;
    void target(char (&ssid)[33]) const;              // сеть, к которой подключается или подключён
    uint8_t reason() const { return reason_.load(); } // последний отказ, wifi_err_reason_t
    // Итог - joined. Пустое имя - забыть сеть и отключиться.
    void join(const char* ssid, const char* pass);
    // Итог - scan_done своему слушателю; false - эфир занят поиском или
    // подключением. Список читает take, false - кончился.
    bool scan(Client client, const char* ssid);
    bool take(wifi_ap_record_t& ap);

private:
    struct Net {
        char ssid[33] = {};
        char pass[65] = {};
        bool operator==(const Net& other) const;
    };
    enum class State : uint8_t { Idle, Connecting, Online };

    static void on_event(void* self, esp_event_base_t base, int32_t id, void* data);
    void asked(const Net& net);
    void connect(const Net& net);
    void connected();
    void disconnected(uint32_t reason);
    void timer();
    void arm(uint32_t ms);
    void load();
    void save();

    void tell_joined(uint32_t code);

    Listener listeners_[2];
    std::atomic<Client> scanner_{Client::None};
    std::atomic<bool> online_{false}, connecting_{false};
    std::atomic<uint8_t> reason_{0};
    State state_ = State::Idle;
    Net saved_, now_, next_;           // сохранённая, нынешняя, ждущая разрыва
    bool switching_           = false; // разрыв свой, за ним - next_
    bool answer_              = false; // join ждёт итога
    bool timed_out_           = false;
    esp_timer_handle_t timer_ = nullptr;
};

} // namespace esp32bridge
