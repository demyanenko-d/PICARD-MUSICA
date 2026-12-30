// SPDX-License-Identifier: MIT
// Мост ESP32-C3: план - project_docs/esp_bridge_plan.md.
#include "esp_random.h"
#include "esp_timer.h"

#include "at_channel.h"
#include "bench.h"
#include "control.h"
#include "net/bridge/mux.h"
#include "nvs_flash.h"
#include "usb_port.h"
#include "wifi.h"

namespace {

using namespace esp32bridge;

constexpr uint32_t kWakeMs = 5; // чтобы повторить HELLO, если порт молчит

UsbPort s_port;
Bench s_bench;
Wifi s_wifi;
AtChannel s_at;
Control s_control;
net::bridge::Mux s_mux;

void link_task(void*) {
    net::bridge::Events events;
    events.session = [](void*, bool up) {
        if (up) s_bench.reset();
    };
    s_mux.start(esp_random() | 1u, events);
    s_bench.attach(s_mux);
    s_control.start(s_mux, s_bench, s_wifi, xTaskGetCurrentTaskHandle());
    s_at.start(s_mux, s_wifi, xTaskGetCurrentTaskHandle()); // его задача запустит Wi-Fi
    s_port.start(xTaskGetCurrentTaskHandle());

    static uint8_t bytes[1024], frame[net::bridge::kFrameWire];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kWakeMs));
        for (bool busy = true; busy;) {
            busy             = false;
            const uint32_t n = s_port.read(bytes, sizeof(bytes));
            if (n != 0) {
                s_mux.receive(bytes, n);
                busy = true;
            }
            if (s_port.write_room() < sizeof(frame)) continue;
            const uint32_t out = s_mux.send(frame, static_cast<uint32_t>(esp_timer_get_time()));
            if (out != 0) {
                s_port.write(frame, out);
                busy = true;
            }
        }
    }
}

} // namespace

extern "C" void app_main() {
    if (nvs_flash_init() != ESP_OK) {
        // Раздел не читается: сохранённого в нём уже нет.
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }
    xTaskCreate(link_task, "link", 4096, nullptr, 10, nullptr);
}
