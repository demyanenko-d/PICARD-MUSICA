// SPDX-License-Identifier: MIT
#include "at_channel.h"

#include "esp_timer.h"

namespace esp32bridge {

namespace {

constexpr uint32_t kPollMs = 2; // сокеты задачу не будят

} // namespace

void AtChannel::start(net::bridge::Mux& mux, Wifi& wifi, TaskHandle_t link) {
    net_.attach(wifi);
    wifi_ = &wifi;
    link_ = link;
    in_   = xStreamBufferCreate(kRing, 1);
    out_  = xStreamBufferCreate(kRing, 1);

    net::bridge::Port port;
    port.self = this;
    port.pull = [](void* self, uint8_t* to, uint32_t cap) {
        AtChannel& c     = *static_cast<AtChannel*>(self);
        const uint32_t n = xStreamBufferReceive(c.out_, to, cap, 0);
        if (n != 0) xTaskNotifyGive(c.task_);
        return n;
    };
    port.take = [](void* self, const uint8_t* p, uint32_t n) {
        AtChannel& c = *static_cast<AtChannel*>(self);
        xStreamBufferSend(c.in_, p, n, 0);
        xTaskNotifyGive(c.task_);
    };
    port.room = [](void* self) -> uint32_t { return xStreamBufferSpacesAvailable(static_cast<AtChannel*>(self)->in_); };
    xTaskCreate([](void* self) { static_cast<AtChannel*>(self)->run(); }, "at", 8192, this, 5, &task_);
    mux.attach(net::bridge::Channel::At, port);
}

void AtChannel::run() {
    static uint8_t in[256], out[512];
    uint32_t in_n = 0, in_at = 0;
    wifi_->start(); // долго: не в задаче связи
    modem_.start(net_);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kPollMs));
        for (bool busy = true; busy;) {
            busy = net_.poll(modem_);
            modem_.tick(static_cast<uint32_t>(esp_timer_get_time() / 1000));
            if (in_at == in_n) {
                in_at = 0;
                in_n  = xStreamBufferReceive(in_, in, sizeof(in), 0);
                // Кольцо опустело: хосту можно назвать новый предел.
                if (in_n != 0) xTaskNotifyGive(link_);
            }
            const uint32_t used  = modem_.receive(in + in_at, in_n - in_at);
            in_at               += used;
            const uint32_t room  = xStreamBufferSpacesAvailable(out_);
            const uint32_t n     = modem_.pull(out, room < sizeof(out) ? room : sizeof(out));
            if (n != 0) {
                xStreamBufferSend(out_, out, n, 0);
                xTaskNotifyGive(link_);
            }
            busy |= used != 0 || n != 0;
        }
    }
}

} // namespace esp32bridge
