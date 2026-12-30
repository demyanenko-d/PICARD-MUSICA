// SPDX-License-Identifier: MIT
#pragma once

// Порт USB Serial/JTAG без потерь. Обработчик драйвера ESP-IDF кладёт пакет в
// кольцо, не глядя, влез ли он. Здесь при полном кольце пакет остаётся в FIFO:
// контроллер отвечает хосту NAK, и тот ждёт.

#include <atomic>
#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace esp32bridge {

class UsbPort {
public:
    // Обработчик будит task после приёма и когда освободилось место.
    void start(TaskHandle_t task);

    uint32_t read(uint8_t* out, uint32_t cap);
    uint32_t write_room() const { return kTx - (tx_in_.load() - tx_out_.load()); }
    void write(const uint8_t* p, uint32_t n); // не больше write_room

private:
    // На передачу - кадр в пути и следующий: дольше отчёт HID ждать не должен.
    static constexpr uint32_t kRx = 4096, kTx = 1024, kPacket = 64;

    static void isr(void* self);
    void take_packet();
    void give_packet();

    TaskHandle_t task_ = nullptr;
    std::atomic<uint32_t> rx_in_{0}, rx_out_{0}, tx_in_{0}, tx_out_{0};
    bool tx_full_packet_ = false; // после полного пакета нужен пустой
    uint8_t rx_[kRx];
    uint8_t tx_[kTx];
};

} // namespace esp32bridge
