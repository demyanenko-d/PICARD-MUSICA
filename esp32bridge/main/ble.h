// SPDX-License-Identifier: MIT
#pragma once

// Bluetooth LE модуля на стеке NimBLE: поиск, сопряжение, подключение к
// знакомым устройствам. Работает в задаче стека, просьбы приходят очередью.
//
// Радио занято чем-то одним. По старшинству: подключение к названному
// устройству, поиск, ожидание знакомых.

#include <cstdint>

#include "ble_device.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "hid_queue.h"
#include "net/bridge/control.h"
#include "net/bridge/mux.h"
#include "nimble/nimble_port.h"

namespace esp32bridge {

class Control;

class Ble {
public:
    void start(Control& control, net::bridge::Mux& mux, TaskHandle_t link);
    // Просьба хоста; value - секунды поиска или вид адреса.
    void ask(net::bridge::Ask what, uint8_t value, const uint8_t* address);

private:
    static constexpr uint32_t kFound = 24, kKnown = 8;

    struct Request {
        net::bridge::Ask what;
        uint8_t value;
        ble_addr_t address;
    };
    enum class Busy : uint8_t { None, Scan, Target, Known };

    static int on_gap(ble_gap_event* event, void* self);
    void handle(const Request& r);
    void act();  // занять радио следующим делом
    void stop(); // освободить; дальше - act
    bool scan();
    bool connect(const ble_addr_t* address, int32_t ms);
    bool await_known();
    int gap(ble_gap_event& event);
    void found(const ble_gap_event& event);
    void linked(uint16_t connection);
    void tell_state(const BleDevice& d, net::bridge::BtLife life, int error);
    void tell_all(const BleDevice& d);
    void tell_known();
    BleDevice* by_connection(uint16_t connection);
    BleDevice* by_address(const ble_addr_t& address);

    Control* control_ = nullptr;
    HidQueue hid_;
    QueueHandle_t requests_ = nullptr;
    ble_npl_event wake_     = {};
    bool synced_            = false;
    Busy busy_              = Busy::None;
    uint32_t scan_seconds_  = 0; // ждёт своей очереди
    bool target_set_        = false;
    bool repaired_          = false; // ключи уже стирали и сопрягались заново
    ble_addr_t target_      = {};
    BleDevice devices_[net::bridge::kBtDevices];
    // Найденное этим поиском. Мест нет - уходит то, что дольше не слышно: у
    // телефонов адрес меняется.
    struct Found {
        net::bridge::BtFoundTell tell;
        uint32_t seen = 0, told = 0; // мс
    };
    Found found_[kFound];
    uint32_t found_n_ = 0;
};

} // namespace esp32bridge
