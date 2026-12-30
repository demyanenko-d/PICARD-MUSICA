// SPDX-License-Identifier: MIT
#pragma once

// Хост Bluetooth для устройств ввода: соединения, сопряжение, каналы L2CAP,
// HID поверх Classic (SDP) и поверх LE (GATT). Сам соединяется только с
// устройствами, выбранными пользователем (BondStore). Без платформы: обмен с
// адаптером, случайные числа и отчёты - через HostPort.

#include <cstdint>

#include "net/bt/hci.h"

namespace net::bt {

inline constexpr uint32_t kLinks = 4;
inline constexpr uint32_t kBonds = 8;

// Сопряжённое устройство, лежит в настройках байт в байт.
struct Bond {
    uint8_t flags; // 0 - место пусто
    uint8_t kind;  // DeviceKind
    uint8_t addr[6];
    uint8_t key[16];  // ключ связи Classic или LTK
    uint8_t key_type; // Classic: вид ключа по событию адаптера
    uint8_t ediv[2];  // LE
    uint8_t rand[8];  // LE
    char name[21];    // с нулём
};
static_assert(sizeof(Bond) == 56, "the bond is stored byte for byte");
inline constexpr uint8_t kBondUsed   = 1;
inline constexpr uint8_t kBondLe     = 2;
inline constexpr uint8_t kBondRandom = 4; // адрес LE случайный

inline constexpr uint32_t kTopKeys = 12;
struct BondStore {
    Bond bond[kBonds];
    uint16_t top[kBonds][kTopKeys]; // верхний ряд клавиатуры: devices::hid::fkey_code

    void erase(uint32_t i) {
        bond[i] = Bond{};
        for (uint16_t& k : top[i]) {
            k = 0;
        }
    }
};

enum class Fault : uint8_t {
    None,
    NoAnswer, // устройство не отвечает на вызов
    Refused,  // адаптер или устройство отказали в соединении
    Pairing,  // сопряжение не прошло или ключ устройством забыт
    NoHid,    // службы HID нет или её описание не прочиталось
    Lost,     // связь оборвалась до конца подключения
    Busy,     // все соединения заняты
    Full,     // нет места для сопряжённых
};

enum class Phase : uint8_t { None, Connecting, Pairing, Passkey, Opening, Done, Failed };

// Подключение по слову пользователя, одно.
struct Attempt {
    Phase phase;
    Fault fault;
    uint8_t digits; // знаков кода, который набирают на клавиатуре
    uint32_t passkey;
};

struct HidInfo {
    DeviceKind kind;
    uint8_t addr[6];
    uint16_t vid, pid; // 0 - неизвестны
};

struct HostPort {
    void* self = nullptr;
    // Команда и пакет данных целиком; false - занято, повторится.
    bool (*command)(void* self, const uint8_t* p, uint32_t n) = nullptr;
    bool (*data)(void* self, const uint8_t* p, uint32_t n)    = nullptr;
    void (*random)(void* self, uint8_t* p, uint32_t n)        = nullptr;
    // Запуск адаптера и конец поиска - как у HciPort.
    void (*ready)(void* self, bool ok, uint16_t opcode) = nullptr;
    void (*search_end)(void* self)                      = nullptr;
    // Устройство готово: desc - дескриптор отчётов, живёт до возврата. false -
    // устройство не нужно, соединение закрывается.
    bool (*hid_open)(void* self, uint32_t link, const HidInfo& info, const uint8_t* desc, uint32_t n) = nullptr;
    // Отчёт как по USB: с номером впереди, если в дескрипторе есть номера.
    void (*hid_report)(void* self, uint32_t link, const uint8_t* p, uint32_t n) = nullptr;
    void (*hid_close)(void* self, uint32_t link)                                = nullptr;
};

class Host {
public:
    // bonds живёт дольше хоста и правится им: новые ключи, "забыть".
    void start(const HostPort& port, BondStore& bonds, uint32_t now_us);
    // Адаптера нет: соединения закрыты без обмена.
    void stop();
    void step(uint32_t now_us);
    void event_packet(const uint8_t* p, uint32_t n, uint32_t packet_bytes) { hci_.packet(p, n, packet_bytes); }
    void data_packet(const uint8_t* p, uint32_t n, uint32_t packet_bytes);

    const Hci& hci() const { return hci_; }

    // Поиск. false - идёт подключение или адаптер не готов.
    bool search();
    void stop_search();
    bool searching() const { return search_wanted_ || hci_.searching(); }

    // Подключить найденное (с сопряжением) или сопряжённое. false - занято.
    bool connect(const Device& d);
    bool connect_bond(uint32_t i);
    void cancel();
    const Attempt& attempt() const { return attempt_; }
    // Подключение - с новым сопряжением, а не по сохранённому ключу.
    bool pairs() const { return attempt_pairs_; }
    // Сохранённый ключ не подошёл (другой адаптер, устройство его забыло):
    // то же устройство - с новым сопряжением.
    bool can_pair_again() const { return attempt_.phase == Phase::Failed && attempt_.fault == Fault::Pairing && !attempt_pairs_; }
    bool pair_again() { return can_pair_again() && connect(Device{target_}); }

    // Отчёт устройству, с номером, не длиннее 38 байт. Пока только Classic.
    bool hid_ready(uint32_t link) const { return link < kLinks && link_[link].stage == Stage::Ready && !link_[link].le && sends_ != kSends; }
    bool hid_send(uint32_t link, const uint8_t* p, uint32_t n);

    // Перед перезапуском платы: закрыть соединения и сбросить адаптер. true -
    // сброшен. Дальше только start.
    bool shut_down();

    bool connected(uint32_t bond) const;
    // Место сопряжённого по соединению; kBonds - нет.
    uint32_t bond_of(uint32_t link) const;
    // Отключить; само не подключится до connect_bond или перезапуска.
    void disconnect_bond(uint32_t bond);
    void forget(uint32_t bond);

    // Порченые пакеты данных и потерянные отправки.
    uint32_t broken() const { return broken_; }
    // Пакеты данных соединения, о котором события ещё не было или уже нет.
    uint32_t strange() const { return strange_; }
    uint32_t lost_sends() const { return lost_sends_; }

private:
    static constexpr uint32_t kMtu        = 256; // наибольший кадр L2CAP к нам
    static constexpr uint32_t kDataBytes  = 1024;
    static constexpr uint32_t kSends      = 12;
    static constexpr uint32_t kReports    = 12; // входных отчётов у LE
    static constexpr uint32_t kChannels   = 3;
    static constexpr uint8_t kNobody      = 0xff;
    static constexpr uint16_t kFirstCid   = 0x40;
    static constexpr uint32_t kSendBytes  = 40;
    static constexpr uint32_t kFrameBytes = 4; // длина и канал

    enum class Stage : uint8_t {
        Free,
        Secure,   // проверка ключа, сопряжение, шифр
        Keys,     // LE: ждём ключ на будущее
        Wait,     // очередь к описанию: оно читается у одного устройства
        Discover, // SDP или GATT
        Channels, // Classic: каналы HID
        Ready,
        Closing,
    };
    enum Service : uint8_t { Sdp, Control, Interrupt };

    struct Channel {
        uint16_t remote;
        uint8_t flags;
    };
    struct Report {
        uint16_t value, cccd, ref;
        uint8_t id;
    };
    struct Link {
        Stage stage;
        bool le;
        bool ours; // соединение начали мы
        bool encrypted;
        bool plain;   // без проверки ключа и шифра (keyless)
        bool open;    // hid_open принял устройство
        bool retry;   // проверку ключа просить после паузы
        uint8_t asks; // просьб о ней без ответа
        uint8_t addr[6];
        uint8_t addr_type;
        uint8_t in_flight; // пакетов в адаптере
        uint16_t handle;
        uint16_t vid, pid;
        uint32_t since_us; // начало стадии
        uint32_t rx_bytes;
        Channel channel[kChannels];
        Report report[kReports];
        uint8_t reports;
        uint8_t rx[kFrameBytes + kMtu];
    };
    struct Send {
        uint16_t handle;
        uint8_t bytes;
        bool le;
        uint8_t data[8 + kSendBytes];
    };
    // Чтение описания устройства: одно на всех, по очереди.
    enum class Ask : uint8_t { None, SdpId, SdpHid, Mtu, Services, Attributes, Refs, Id, Map, Notify };
    struct Discovery {
        uint8_t link;
        Ask ask;
        uint8_t report; // LE: какой отчёт читается
        uint16_t mtu;
        uint16_t first, last, map; // LE: границы службы и карта отчётов
        uint32_t bytes;
        uint8_t data[kDataBytes];
    };
    struct Smp {
        uint8_t request[7], response[7];
        uint8_t tk[16], random[16], confirm[16];
    };
    enum class Le : uint8_t { None, Background, Target, Cancel };
    enum class Step : uint8_t { Idle, Prepare, Page, Link };
    enum class Shut : uint8_t { No, Links, Reset, Quiet, Done };

    // host.cpp
    void done(uint16_t opcode, uint8_t status, const uint8_t* p, uint32_t n);
    void event(uint8_t code, const uint8_t* p, uint32_t n);
    void connected_event(uint8_t status, uint16_t handle, const uint8_t* addr, bool le, uint8_t addr_type);
    void encryption_event(uint8_t status, uint16_t handle, bool on);
    void link_step(Link& l);
    void attempt_step();
    void attempt_fail(Fault f);
    void le_cancel();
    // Само не подключать: по слову пользователя или пока отдыхает.
    bool barred(uint32_t i) const { return ((held_ | rest_) >> i & 1u) != 0; }
    void allow(uint32_t i);
    void drop_links();
    void background_step();
    void page_scan();
    void shut_step();
    void frame(Link& l, uint16_t cid, const uint8_t* p, uint32_t n);
    void send(Link& l, uint16_t cid, const uint8_t* p, uint32_t n);
    void send_step();
    void fail(Link& l, Fault f);
    void close(Link& l);
    void free_link(Link& l);
    void stage(Link& l, Stage s);
    void secured(Link& l);
    void described(Link& l, const uint8_t* desc, uint32_t n);
    void finish(Link& l);
    bool command(uint16_t opcode, const uint8_t* p = nullptr, uint32_t n = 0);
    bool command_handle(uint16_t opcode, uint16_t handle, uint8_t extra, bool has_extra);
    Link* by_handle(uint16_t handle);
    Link* by_addr(const uint8_t* addr, bool le);
    const Link* by_bond(const Bond& b) const;
    Bond* bond_for(const uint8_t* addr, bool le);
    void bond_store(const Link& l);
    bool is_attempt(const Link& l) const;
    uint32_t index(const Link& l) const { return static_cast<uint32_t>(&l - link_); }

    // classic.cpp
    void classic_pairing(uint8_t code, const uint8_t* p, uint32_t n);
    void classic_signal(Link& l, const uint8_t* p, uint32_t n);
    void classic_command(Link& l, uint8_t code, uint8_t id, const uint8_t* p, uint32_t n);
    void signal(Link& l, uint8_t code, uint8_t id, const uint8_t* p, uint32_t n);
    void channel_open(Link& l, Service s);
    void channel_configure(Link& l, Channel& c);
    void channel_ready(Link& l, Channel& c);
    void classic_describe(Link& l);
    static bool classic_open(const Link& l);
    void classic_channels(Link& l);
    void classic_frame(Link& l, Service s, const uint8_t* p, uint32_t n);
    void sdp_ask(Link& l, const uint8_t* more, uint32_t n);
    void sdp_answer(Link& l, const uint8_t* p, uint32_t n);

    // le.cpp
    void le_pair(Link& l);
    void le_smp(Link& l, const uint8_t* p, uint32_t n);
    void le_encrypt(Link& l, const uint8_t* key, const uint8_t* rand, const uint8_t* ediv);
    void le_signal(Link& l, const uint8_t* p, uint32_t n);
    void le_describe(Link& l);
    void le_ask(Link& l, Ask a);
    void le_attributes(Link& l, const uint8_t* p, uint32_t n);
    void le_att(Link& l, const uint8_t* p, uint32_t n);
    void le_next_report(Link& l, bool notify);

    HostPort port_;
    BondStore* bonds_;
    Hci hci_;
    Link link_[kLinks];
    Send send_[kSends];
    uint8_t send_at_, sends_;
    Discovery disc_;
    Smp smp_;
    Bond fresh_; // ключ устройства, которое сопрягается
    Attempt attempt_;
    Device target_;
    Step step_;
    Le le_;
    Shut shut_;
    uint32_t shut_us_;
    bool attempt_pairs_; // подключение с новым сопряжением
    bool search_wanted_;
    bool scan_stale_; // набор сопряжённых изменился: ожидание соединений - заново
    bool page_scan_on_;
    uint8_t held_;           // разряд на сопряжённое: само не подключать
    uint8_t rest_;           // то же на время: ключ не подошёл
    uint8_t misses_[kBonds]; // отказов подряд при возвращении
    uint8_t signal_id_;
    uint32_t now_us_;
    uint32_t attempt_us_, le_us_, rest_us_;
    // Сборка пакета данных из пакетов USB.
    uint8_t head_[4];
    uint32_t head_bytes_;
    uint32_t left_;
    uint8_t rx_link_;
    uint32_t broken_, strange_, lost_sends_;
};

const char* fault_name(Fault f);

} // namespace net::bt
