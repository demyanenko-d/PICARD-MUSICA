// SPDX-License-Identifier: MIT
#include "usb_port.h"

#include "esp_intr_alloc.h"
#include "hal/usb_serial_jtag_ll.h"
#include "soc/interrupts.h"

namespace esp32bridge {

namespace {

constexpr uint32_t kGot  = USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT;
constexpr uint32_t kSent = USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY;

portMUX_TYPE s_mask_lock = portMUX_INITIALIZER_UNLOCKED;

void enable(uint32_t mask) {
    portENTER_CRITICAL(&s_mask_lock);
    usb_serial_jtag_ll_ena_intr_mask(mask);
    portEXIT_CRITICAL(&s_mask_lock);
}

} // namespace

void UsbPort::start(TaskHandle_t task) {
    task_ = task;
    ESP_ERROR_CHECK(esp_intr_alloc(ETS_USB_SERIAL_JTAG_INTR_SOURCE, 0, isr, this, nullptr));
    enable(kGot);
}

uint32_t UsbPort::read(uint8_t* out, uint32_t cap) {
    uint32_t at        = rx_out_.load();
    const uint32_t end = rx_in_.load();
    uint32_t n         = 0;
    while (at != end && n < cap) {
        out[n++] = rx_[at++ % kRx];
    }
    rx_out_ = at;
    // Приём мог встать из-за полного кольца; событие пакета не снято.
    if (n != 0) enable(kGot);
    return n;
}

void UsbPort::write(const uint8_t* p, uint32_t n) {
    uint32_t at = tx_in_.load();
    for (uint32_t i = 0; i < n; ++i) {
        tx_[at++ % kTx] = p[i];
    }
    tx_in_ = at;
    enable(kSent);
}

void UsbPort::take_packet() {
    uint32_t at = rx_in_.load();
    if (kRx - (at - rx_out_.load()) < kPacket) {
        usb_serial_jtag_ll_disable_intr_mask(kGot);
        return;
    }
    usb_serial_jtag_ll_clr_intsts_mask(kGot);
    uint8_t packet[kPacket];
    const int n = usb_serial_jtag_ll_read_rxfifo(packet, kPacket);
    for (int i = 0; i < n; ++i) {
        rx_[at++ % kRx] = packet[i];
    }
    rx_in_ = at;
}

void UsbPort::give_packet() {
    const uint32_t at = tx_out_.load();
    uint32_t ready    = tx_in_.load() - at;
    if (ready == 0 && !tx_full_packet_) {
        // Событие не снято: write включит прерывание, и оно сработает сразу.
        usb_serial_jtag_ll_disable_intr_mask(kSent);
        return;
    }
    usb_serial_jtag_ll_clr_intsts_mask(kSent);
    if (usb_serial_jtag_ll_txfifo_writable() == 0) return;
    // Полный пакет хост держит у себя, пока не придёт короткий, хотя бы
    // пустой. Поэтому пакет кончается вместе с кадром, на его нуле.
    if (ready > kPacket) ready = kPacket;
    uint8_t packet[kPacket];
    uint32_t size = 0;
    while (size < ready) {
        packet[size] = tx_[(at + size) % kTx];
        if (packet[size++] == 0) break;
    }
    const uint32_t n = static_cast<uint32_t>(usb_serial_jtag_ll_write_txfifo(packet, size));
    usb_serial_jtag_ll_txfifo_flush();
    tx_full_packet_ = n == kPacket;
    tx_out_         = at + n;
}

void UsbPort::isr(void* self) {
    UsbPort& port         = *static_cast<UsbPort*>(self);
    const uint32_t status = usb_serial_jtag_ll_get_intsts_mask();
    portENTER_CRITICAL_ISR(&s_mask_lock);
    if ((status & kGot) != 0) port.take_packet();
    if ((status & kSent) != 0) port.give_packet();
    portEXIT_CRITICAL_ISR(&s_mask_lock);
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(port.task_, &woken);
    portYIELD_FROM_ISR(woken);
}

} // namespace esp32bridge
