// SPDX-License-Identifier: MIT
#include "hid_queue.h"

#include <cstring>

namespace esp32bridge {

void HidQueue::start(net::bridge::Mux& mux, TaskHandle_t link) {
    link_ = link;
    net::bridge::Port port;
    port.self = this;
    port.pull = [](void* self, uint8_t* out, uint32_t) { return static_cast<HidQueue*>(self)->pull(out); };
    mux.attach(net::bridge::Channel::Hid, port);
}

void HidQueue::push(const uint8_t* p, uint32_t n) {
    if (n > kMost) return;
    portENTER_CRITICAL(&lock_);
    if (in_ - out_ == kReports) ++out_;
    Report& r = reports_[in_++ % kReports];
    r.bytes   = static_cast<uint8_t>(n);
    std::memcpy(r.data, p, n);
    portEXIT_CRITICAL(&lock_);
    xTaskNotifyGive(link_);
}

uint32_t HidQueue::pull(uint8_t* out) {
    uint32_t n = 0;
    portENTER_CRITICAL(&lock_);
    if (in_ != out_) {
        const Report& r = reports_[out_++ % kReports];
        n               = r.bytes;
        std::memcpy(out, r.data, n);
    }
    portEXIT_CRITICAL(&lock_);
    return n;
}

} // namespace esp32bridge
