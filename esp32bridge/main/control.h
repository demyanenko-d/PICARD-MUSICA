// SPDX-License-Identifier: MIT
#pragma once

// Канал Ctrl на стороне модуля: просьбы хоста и сообщения ему.

#include <cstdint>

#include "ble.h"
#include "freertos/FreeRTOS.h"
#include "freertos/message_buffer.h"
#include "net/bridge/control.h"
#include "net/bridge/mux.h"
#include "wifi.h"

namespace esp32bridge {

class Bench;

class Control {
public:
    void start(net::bridge::Mux& mux, Bench& bench, Wifi& wifi, TaskHandle_t link);

    // Из любой задачи, кроме прерываний. Места нет - сообщение пропадает.
    template <class T>
    void tell(const T& message) {
        send(&message, sizeof(message));
    }
    void send(const void* p, uint32_t n);

private:
    static constexpr uint32_t kQueue = 4096; // с запасом на дескрипторы трёх устройств

    void take(const uint8_t* p, uint32_t n);
    void tell_wifi(net::bridge::WifiLife life, uint32_t error);
    void tell_networks();

    net::bridge::Mux* mux_     = nullptr;
    Bench* bench_              = nullptr;
    Wifi* wifi_                = nullptr;
    TaskHandle_t link_         = nullptr;
    MessageBufferHandle_t out_ = nullptr;
    SemaphoreHandle_t lock_    = nullptr; // у кольца один писатель
    Ble ble_;
};

} // namespace esp32bridge
