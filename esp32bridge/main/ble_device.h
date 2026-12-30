// SPDX-License-Identifier: MIT
#pragma once

// Одно устройство HID по Bluetooth LE: разбор его служб, дескриптор отчётов,
// подписка. Всё - в задаче NimBLE. Разобранное хранится, пока устройство спит:
// проснувшейся мыши остаётся зашифровать связь и подписаться.

#include <cstdint>
#include <vector>

#include "host/ble_hs.h"
#include "net/bridge/control.h"

namespace esp32bridge {

class BleDevice {
public:
    struct Host {
        void* self                                          = nullptr;
        void (*ready)(void* self, BleDevice& d)             = nullptr;
        void (*failed)(void* self, BleDevice& d, int error) = nullptr;
    };

    void start(const Host& host, uint8_t number) {
        host_   = host;
        number_ = number;
    }
    // Новое соединение; другой адрес - разобранное не годится.
    void connected(uint16_t connection, const ble_addr_t& address);
    void encrypted(); // связь зашифрована: разбирать или сразу подписаться
    void disconnected() {
        connection_ = BLE_HS_CONN_HANDLE_NONE;
        ready_      = false;
    }
    void forget();

    // Отключено хозяином: само обратно не подключается.
    void hold(bool on) { held_ = on; }
    bool held() const { return held_; }

    bool used() const { return address_.type != kNoAddress; }
    bool linked() const { return connection_ != BLE_HS_CONN_HANDLE_NONE; }
    bool ready() const { return ready_; }
    uint16_t connection() const { return connection_; }
    uint8_t number() const { return number_; }
    const ble_addr_t& address() const { return address_; }
    const net::bridge::BtDeviceTell& about() const { return about_; }
    const std::vector<uint8_t>& descriptor() const { return descriptor_; }

    // Отчёт для хоста из пришедшего значения: номер устройства, номер отчёта,
    // данные. 0 - значение не отчёт.
    uint32_t report(uint16_t handle, const os_mbuf* om, uint8_t* out, uint32_t cap) const;

private:
    static constexpr uint8_t kNoAddress   = 0xff;
    static constexpr uint32_t kReports    = 16;
    static constexpr uint32_t kDescriptor = 2048;

    // По порядку; next переходит к следующему.
    enum class Step : uint8_t { Mtu, Services, Characteristics, Descriptors, References, Map, Name, PnpFind, PnpRead, Subscribe, Done };
    struct Report {
        uint16_t value = 0, end = 0; // значение и последний описатель
        uint16_t notify = 0, reference = 0;
        uint8_t id = 0;
    };

    void run();
    void next(Step step) {
        step_ = step;
        at_   = 0;
        run();
    }
    void again() { // следующий отчёт того же шага
        ++at_;
        run();
    }
    void fail(int error) { host_.failed(host_.self, *this, error); }

    static int on_mtu(uint16_t, const ble_gatt_error*, uint16_t, void* self);
    static int on_service(uint16_t, const ble_gatt_error* e, const ble_gatt_svc* s, void* self);
    static int on_characteristic(uint16_t, const ble_gatt_error* e, const ble_gatt_chr* c, void* self);
    static int on_descriptor(uint16_t, const ble_gatt_error* e, uint16_t, const ble_gatt_dsc* d, void* self);
    static int on_reference(uint16_t, const ble_gatt_error* e, ble_gatt_attr* a, void* self);
    static int on_map(uint16_t, const ble_gatt_error* e, ble_gatt_attr* a, void* self);
    static int on_name(uint16_t, const ble_gatt_error* e, ble_gatt_attr* a, void* self);
    static int on_pnp_found(uint16_t, const ble_gatt_error* e, const ble_gatt_chr* c, void* self);
    static int on_pnp(uint16_t, const ble_gatt_error* e, ble_gatt_attr* a, void* self);
    static int on_subscribed(uint16_t, const ble_gatt_error* e, ble_gatt_attr* a, void* self);

    Host host_;
    uint8_t number_      = 0;
    Step step_           = Step::Mtu;
    bool known_          = false; // разобрано раньше
    bool ready_          = false;
    bool held_           = false;
    uint32_t at_         = 0;
    uint16_t connection_ = BLE_HS_CONN_HANDLE_NONE;
    ble_addr_t address_  = {kNoAddress, {}};
    uint16_t hid_from_ = 0, hid_to_ = 0, info_from_ = 0, info_to_ = 0;
    uint16_t map_ = 0, pnp_ = 0;
    uint32_t reports_n_ = 0;
    Report reports_[kReports];
    std::vector<uint8_t> descriptor_;
    net::bridge::BtDeviceTell about_;
};

} // namespace esp32bridge
