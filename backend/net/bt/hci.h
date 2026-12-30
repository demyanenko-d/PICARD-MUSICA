// SPDX-License-Identifier: MIT
#pragma once

// Адаптер Bluetooth через HCI: запуск, сведения о чипе, поиск устройств
// Classic и LE. Без платформы: команды отдаются порту, события приходят
// пакетами точки прерываний (Bluetooth Core, том 4, части B и E).

#include <cstdint>

namespace net::bt {

// Ответы адаптера на команды запуска.
struct AdapterInfo {
    uint8_t addr[6]; // младший байт первым
    uint8_t hci_version;
    uint16_t hci_revision;
    uint16_t company; // изготовитель чипа по списку Bluetooth SIG
    uint16_t lmp_subversion;
    bool classic;
    bool le;
    uint16_t acl_bytes, acl_packets; // буфер данных чипа
    uint16_t le_bytes, le_packets;   // 0 - общий с Classic
};

enum class DeviceKind : uint8_t { Other, Keyboard, Mouse, KeyboardMouse, Gamepad, Hid };

struct Device {
    uint8_t addr[6];
    uint8_t addr_type; // только у LE: 0 - постоянный, 1 - случайный
    bool le;
    int8_t rssi;
    DeviceKind kind;
    uint32_t cod;          // класс устройства Classic
    uint16_t appearance;   // вид устройства LE
    uint8_t page_scan;     // Classic: порядок опроса и часы, для соединения
    uint16_t clock_offset; // разряд 15 - часы известны
    bool name_asked;
    char name[32]; // пустое - в ответе имени нет
};

struct HciPort {
    void* self = nullptr;
    // Команда целиком; false - порт занят, повторится на следующем step.
    bool (*command)(void* self, const uint8_t* p, uint32_t n) = nullptr;
    // Запуск окончен: ok - адаптер отвечает, иначе молчит на команду opcode.
    void (*ready)(void* self, bool ok, uint16_t opcode) = nullptr;
    // Команда отвергнута адаптером, работа продолжается; kNoReply - молчит на
    // команду запуска, без которой можно обойтись.
    void (*refused)(void* self, uint16_t opcode, uint8_t status) = nullptr;
    void (*search_end)(void* self)                               = nullptr;
    // Ответ на команду queue(): p - за байтом состояния; kNoReply - молчание.
    void (*done)(void* self, uint16_t opcode, uint8_t status, const uint8_t* p, uint32_t n) = nullptr;
    // Событие не про команды и не про поиск.
    void (*event)(void* self, uint8_t code, const uint8_t* p, uint32_t n) = nullptr;
};

class Hci {
public:
    static constexpr uint32_t kMaxDevices = 24;
    static constexpr uint8_t kNoReply     = 0xff;

    void start(const HciPort& port, uint32_t now_us);
    void stop() { state_ = State::Off; }
    // Пакет точки прерываний; packet_bytes - её наибольший пакет: короткий
    // пакет кончает событие.
    void packet(const uint8_t* p, uint32_t n, uint32_t packet_bytes);
    void step(uint32_t now_us);

    // Поиск около 20 с: два раза по 5 с Classic и LE. Имена устройств ввода
    // Classic, не приславших имя, спрашиваются отдельно. false - адаптер не
    // готов или занят.
    bool search();
    void stop_search() { stop_ = true; }
    // Команда соединений: уходят по одной, по порядку. false - не готов или
    // очередь полна.
    bool queue(uint16_t opcode, const uint8_t* data = nullptr, uint32_t n = 0);
    bool queue_empty() const { return queued_ == 0 && open_ == 0; }
    bool ready() const { return state_ == State::Idle || state_ == State::Search; }
    bool starting() const { return state_ == State::Start; }
    bool searching() const { return state_ == State::Search; }

    const AdapterInfo& info() const { return info_; }
    uint32_t devices() const { return devices_; }
    const Device& device(uint32_t i) const { return device_[i]; }
    // События с неверной длиной и лишние байты за событием.
    uint32_t broken() const { return broken_; }
    uint32_t surplus() const { return surplus_; }

private:
    enum class State : uint8_t { Off, Start, Idle, Search, Dead };
    enum class Wait : uint8_t { None, Reply, Inquiry, LeScan, Name };

    void queue_step();
    void next_command();
    bool skip(uint32_t i) const;
    void end_list();
    bool ask_name();
    bool send(uint16_t opcode, const uint8_t* data, uint32_t n);
    void remote_name(const uint8_t* p, uint32_t n);
    void no_reply();
    void fail(uint16_t opcode);
    void finished(uint16_t opcode, uint8_t status, const uint8_t* p, uint32_t n);
    void event(uint8_t code, const uint8_t* p, uint32_t n);
    void answer(uint16_t opcode, const uint8_t* p, uint32_t n);
    void inquiry_result(uint8_t code, const uint8_t* p, uint32_t n);
    void le_reports(const uint8_t* p, uint32_t n);
    Device* device_for(const uint8_t* addr, bool le, uint8_t addr_type);

    static constexpr uint32_t kQueue = 16;
    struct Queued {
        uint8_t bytes;
        uint8_t data[3 + 32];
    };

    HciPort port_;
    AdapterInfo info_;
    Device device_[kMaxDevices];
    uint8_t event_[2 + 255];
    uint32_t event_bytes_;
    Queued queue_[kQueue];
    uint8_t queue_at_, queued_;
    uint16_t open_; // команда очереди, на которую ждём ответа
    uint32_t open_us_;
    uint32_t devices_;
    uint32_t broken_, surplus_;
    uint32_t now_us_, sent_us_;
    uint32_t heard_us_; // последнее событие
    uint8_t next_;      // номер команды в списке запуска или поиска
    uint8_t tries_;
    uint8_t silent_; // команд без ответа подряд
    uint8_t round_;
    bool stop_;
    bool inquiry_on_, scan_on_;
    State state_;
    Wait wait_;
};

// Поля ответа: пары длина, вид, данные - одинаковы у EIR Classic и рекламы LE.
void read_ad_fields(Device& d, const uint8_t* p, uint32_t n);
const char* kind_name(DeviceKind k);

} // namespace net::bt
