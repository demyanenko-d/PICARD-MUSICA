// SPDX-License-Identifier: MIT
#pragma once

// Геймпады Xbox по проводу: класс USB 0xFF без дескриптора HID, поэтому
// свой драйвер класса TinyUSB. Пакет переводится в общий отчёт геймпада и
// дальше идёт путём геймпада HID.
//
// Только Core1, как и весь хост.

#include <cstdint>

#include "tusb.h"

namespace rp2350::usb {

// Драйвер зовёт хост: роль геймпада и отчёт. take - false,
// когда геймпады выключены настройкой; slot - слот геймпада, у третьего
// геймпада kPadNoSlot. Отпускает роль pad_drop (usb_internal.h).
bool xbox_pad_take(uint8_t dev_addr, uint8_t& slot);
void xbox_pad_report(uint8_t slot, const uint8_t* report, uint16_t len);

// Драйвер класса TinyUSB: массив драйверов приложения собирает ядро хоста.
bool xbox_init();
bool xbox_deinit();
uint16_t xbox_open(uint8_t rhport, uint8_t addr, const tusb_desc_interface_t* itf, uint16_t max_len);
bool xbox_set_config(uint8_t addr, uint8_t itf_num);
bool xbox_xfer_cb(uint8_t addr, uint8_t ep, xfer_result_t result, uint32_t bytes);
void xbox_close(uint8_t addr);

} // namespace rp2350::usb
