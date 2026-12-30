// SPDX-License-Identifier: MIT
// USB-хоста на ПК нет: контракт platform/usb_host.h закрывается пустышкой.
// Цикл сеанса зовёт виток на обеих сборках, и без этого хостовая не
// собиралась бы.

#include "platform/bluetooth.h"
#include "platform/usb_host.h"

void platform::usb_host_task() {}

void platform::usb_host_task_in_wait() {}

void platform::usb_host_set_wait_service(util::ServiceFn, void*) {}

void platform::usb_host_expect(bool, bool) {}

uint32_t platform::usb_host_devices(UsbDevice*, uint32_t) {
    return 0;
}

uint32_t platform::usb_host_hid(UsbHidItf*, uint32_t) {
    return 0;
}

platform::BtAdapter platform::bt_adapter() {
    return {};
}
bool platform::bt_search() {
    return false;
}
void platform::bt_search_stop() {}
uint32_t platform::bt_device_count() {
    return 0;
}
bool platform::bt_device(uint32_t, BtDevice&) {
    return false;
}
bool platform::bt_connect(uint32_t) {
    return false;
}
platform::BtAttempt platform::bt_attempt() {
    return {};
}
void platform::bt_cancel() {}
bool platform::bt_pair_again() {
    return false;
}
bool platform::bt_saved(uint32_t, BtSaved&) {
    return false;
}
bool platform::bt_saved_connect(uint32_t) {
    return false;
}
void platform::bt_saved_disconnect(uint32_t) {}
void platform::bt_saved_forget(uint32_t) {}
bool platform::bt_fkeys_start(uint32_t) {
    return false;
}
platform::BtFKeys platform::bt_fkeys() {
    return {};
}
void platform::bt_fkeys_skip() {}
void platform::bt_fkeys_stop() {}
bool platform::bt_shut_down() {
    return true;
}
const uint8_t* platform::bt_saved_store() {
    return nullptr;
}
uint32_t platform::usb_host_pads(UsbPad*, uint32_t) {
    return 0;
}
