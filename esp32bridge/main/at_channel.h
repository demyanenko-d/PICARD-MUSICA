// SPDX-License-Identifier: MIT
#pragma once

// Канал At: виртуальный ESP8266 в своей задаче, ниже связи с хостом -
// рукопожатие TLS занимает ядро на сотни миллисекунд, а отчёт HID ждать не
// должен. Между задачами - два кольца; пока хост не даёт предела, ответы
// стоят в кольце, модем не читает сокет.

#include <cstdint>

#include "at/at_modem.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "net/bridge/mux.h"
#include "socket_net.h"

namespace esp32bridge {

class AtChannel {
public:
    // link - задача связи, её будят новые байты.
    void start(net::bridge::Mux& mux, Wifi& wifi, TaskHandle_t link);

private:
    static constexpr uint32_t kRing = 2048;

    void run();

    Wifi* wifi_        = nullptr;
    TaskHandle_t link_ = nullptr, task_ = nullptr;
    StreamBufferHandle_t in_ = nullptr, out_ = nullptr; // от хоста, к хосту
    SocketNet net_;
    AtModem modem_;
};

} // namespace esp32bridge
