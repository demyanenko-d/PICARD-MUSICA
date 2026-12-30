// SPDX-License-Identifier: MIT
#pragma once

// Сообщения каналов Ctrl и Hid моста ESP32-C3. Ctrl: первый байт - вид, дальше
// поля как есть. Hid, к хосту: номер устройства и отчёт - такой же, как по
// USB, с номером отчёта впереди, если номера есть.
// Плата, модуль и ПК - с младшим байтом вперёд, размеры проверены ниже.

#include <cstdint>

namespace net::bridge {

// Модулю.
enum class Ask : uint8_t {
    State        = 1,  // ответ - StateTell
    Source       = 2,  // SourceAsk
    BtScan       = 3,  // BtScanAsk; ответы - BtFoundTell, в конце BtScanned
    BtConnect    = 4,  // BtAddressAsk; дальше BtStateTell
    BtForget     = 5,  // BtAddressAsk: разорвать и стереть ключи
    BtList       = 6,  // повторить всё о сопряжённых и подключённых: хост начал сеанс
    BtDisconnect = 7,  // BtAddressAsk: разорвать и не подключать, пока не попросят
    WifiState    = 8,  // ответ - WifiTell
    WifiScan     = 9,  // ответы - WifiFoundTell, в конце WifiScanned
    WifiJoin     = 10, // WifiJoinAsk; дальше WifiTell
};

// От модуля.
enum class Tell : uint8_t {
    State        = 1,
    BtFound      = 2,
    BtScanned    = 3,
    BtState      = 4,
    BtDevice     = 5,
    BtDescriptor = 6,
    Wifi         = 7, // WifiTell: на просьбу и при каждой перемене
    WifiFound    = 8,
    WifiScanned  = 9,
};

inline constexpr uint32_t kBtDevices = 3;

// Замер: послать в Net2 столько байт.
struct SourceAsk {
    Ask kind            = Ask::Source;
    uint8_t reserved[3] = {};
    uint32_t bytes      = 0;
};

struct BtScanAsk {
    Ask kind        = Ask::BtScan;
    uint8_t seconds = 0; // 0 - прекратить
};

struct StateTell {
    Tell kind             = Tell::State;
    uint8_t reserved[3]   = {};
    uint32_t uptime_ms    = 0;
    uint32_t reset_reason = 0; // esp_reset_reason
    uint32_t damaged      = 0;
    uint32_t restarts     = 0;
    uint32_t heap = 0, heap_least = 0;
};

// Устройство в эфире: сразу, когда узнано новое, и раз в секунду, пока его
// слышно. На BtList - ещё и сопряжённые, у них rssi - ноль.
struct BtFoundTell {
    Tell kind            = Tell::BtFound;
    uint8_t address_kind = 0;  // 0 - постоянный, 1 - случайный
    uint8_t address[6]   = {}; // младший байт первым
    uint16_t appearance  = 0;  // вид по Bluetooth SIG: 0x03C1 - клавиатура, 0x03C2 - мышь, 0x03C4 - геймпад
    int8_t rssi          = 0;
    bool hid             = false;
    bool paired          = false;
    char name[31]        = {};
};

struct BtAddressAsk {
    Ask kind             = Ask::BtConnect;
    uint8_t address_kind = 0;
    uint8_t address[6]   = {};
};

// Ready приходит последним: описание и дескриптор уже переданы.
enum class BtLife : uint8_t { Connecting, Ready, Lost, Failed };

struct BtStateTell {
    Tell kind            = Tell::BtState;
    uint8_t device       = 0;
    BtLife life          = BtLife::Connecting;
    uint8_t address_kind = 0;
    uint8_t address[6]   = {};
    uint16_t error       = 0; // код NimBLE
    uint16_t interval    = 0; // период опроса, по 1.25 мс
    uint16_t latency     = 0; // сколько опросов устройство вправе пропустить
};

struct BtDeviceTell {
    Tell kind        = Tell::BtDevice;
    uint8_t device   = 0;
    uint16_t vid     = 0;
    uint16_t pid     = 0;
    uint16_t version = 0;
    uint16_t bytes   = 0; // длина дескриптора отчётов
    char name[32]    = {};
};

// Кусок дескриптора; в сообщении данных столько, сколько пришло.
struct BtDescriptorTell {
    static constexpr uint32_t kHead = 4, kMost = 256;

    Tell kind           = Tell::BtDescriptor;
    uint8_t device      = 0;
    uint16_t offset     = 0;
    uint8_t data[kMost] = {};
};

// Сеть запоминается, когда к ней удалось подключиться; не удалось - модуль
// вернётся к прежней. Пустое имя - забыть сеть.
struct WifiJoinAsk {
    Ask kind      = Ask::WifiJoin;
    char ssid[33] = {};
    char pass[65] = {};
};

enum class WifiLife : uint8_t { Offline, Connecting, Online, Failed };
enum class WifiError : uint8_t { None, Timeout, Password, NoNetwork, Other };

struct WifiTell {
    Tell kind       = Tell::Wifi;
    WifiLife life   = WifiLife::Offline;
    WifiError error = WifiError::None;
    int8_t rssi     = 0;
    uint8_t channel = 0;
    uint8_t reason  = 0;  // код отказа ESP-IDF
    char ssid[33]   = {}; // при отказе - та, к которой подключались
    char ip[16] = {}, gate[16] = {}, mask[16] = {};
    char mac[18] = {};
};

struct WifiFoundTell {
    Tell kind       = Tell::WifiFound;
    bool locked     = false; // нужен пароль
    int8_t rssi     = 0;
    uint8_t channel = 0;
    char ssid[33]   = {};
};

static_assert(sizeof(WifiJoinAsk) == 99 && sizeof(WifiTell) == 105 && sizeof(WifiFoundTell) == 37);
static_assert(sizeof(BtAddressAsk) == 8 && sizeof(BtStateTell) == 16 && sizeof(BtDeviceTell) == 42);
static_assert(sizeof(BtDescriptorTell) == BtDescriptorTell::kHead + BtDescriptorTell::kMost);
static_assert(sizeof(SourceAsk) == 8 && sizeof(BtScanAsk) == 2 && sizeof(StateTell) == 28 && sizeof(BtFoundTell) == 44);

} // namespace net::bridge
