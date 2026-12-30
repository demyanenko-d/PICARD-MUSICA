// SPDX-License-Identifier: MIT
#pragma once

// USB-адаптер Bluetooth: класс E0/01/01, команды HCI - управляющими
// обменами, события - точкой прерываний, данные - точками bulk. Один адаптер.
// Только Core1.

#include <cstdint>

#include "tusb.h"

namespace rp2350::usb {

// Память протокола, до подъёма стека; nullptr - адаптеры не берутся.
// saved - сопряжённые из настроек (net::bt::BondStore), nullptr - нет.
inline constexpr uint32_t kBtBytes = 6912; // sizeof проверяется в bt_host.cpp
void bt_attach(void* mem, const uint8_t* saved, uint32_t saved_bytes);
// Драйвер класса TinyUSB: массив драйверов приложения собирает ядро хоста.
bool bt_init();
bool bt_deinit();
uint16_t bt_open(uint8_t rhport, uint8_t addr, const tusb_desc_interface_t* itf, uint16_t max_len);
bool bt_set_config(uint8_t addr, uint8_t itf_num);
bool bt_xfer_cb(uint8_t addr, uint8_t ep, xfer_result_t result, uint32_t bytes);
void bt_close(uint8_t addr);

} // namespace rp2350::usb
