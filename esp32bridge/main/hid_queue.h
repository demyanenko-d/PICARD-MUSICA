// SPDX-License-Identifier: MIT
#pragma once

// Отчёты HID к хосту. Хост не успел - пропадает самый старый: последним
// всегда приходит нынешнее состояние, и клавиша не остаётся нажатой.

#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net/bridge/mux.h"

namespace esp32bridge {

class HidQueue {
public:
    static constexpr uint32_t kMost = 72; // устройство, номер отчёта и до 70 байт

    void start(net::bridge::Mux& mux, TaskHandle_t link);
    void push(const uint8_t* p, uint32_t n);

private:
    static constexpr uint32_t kReports = 16;

    struct Report {
        uint8_t bytes = 0;
        uint8_t data[kMost];
    };

    uint32_t pull(uint8_t* out);

    TaskHandle_t link_ = nullptr;
    portMUX_TYPE lock_ = portMUX_INITIALIZER_UNLOCKED;
    uint32_t in_ = 0, out_ = 0;
    Report reports_[kReports];
};

} // namespace esp32bridge
