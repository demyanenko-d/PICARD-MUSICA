// SPDX-License-Identifier: MIT
// Хост Bluetooth: соединения, их стадии, очередь отправки, сборка кадров.

#include "net/bt/host.h"

#include <cinttypes>
#include <cstring>
#include <initializer_list>
#include <new>

#include "platform/log.h"

#include "net/bt/host_defs.h"

namespace net::bt {
namespace {

constexpr uint8_t kEvConnected     = 0x03;
constexpr uint8_t kEvRequest       = 0x04;
constexpr uint8_t kEvDisconnected  = 0x05;
constexpr uint8_t kEvAuthenticated = 0x06;
constexpr uint8_t kEvEncryption    = 0x08;
constexpr uint8_t kEvPacketsDone   = 0x13;
constexpr uint8_t kEvKeyRefresh    = 0x30;
constexpr uint8_t kEvLe            = 0x3e;
constexpr uint8_t kLeConnected     = 0x01;

constexpr uint8_t kPageTimeout    = 0x04; // состояния адаптера
constexpr uint8_t kCollision      = 0x23;
constexpr uint8_t kCollisionOther = 0x2a;
constexpr uint8_t kAclLink        = 1;
constexpr uint32_t kSecond        = 1000000;
constexpr uint32_t kPageUs        = 12 * kSecond; // сам адаптер сдаётся через 5.12 с
constexpr uint32_t kLePageUs      = 20 * kSecond;
constexpr uint32_t kSecureUs      = 30 * kSecond;
constexpr uint32_t kPasskeyUs     = 90 * kSecond;
constexpr uint32_t kKeysUs        = 5 * kSecond;
constexpr uint32_t kWaitUs        = 60 * kSecond;
constexpr uint32_t kDiscoverUs    = 15 * kSecond;
constexpr uint32_t kChannelsUs    = 10 * kSecond;
constexpr uint32_t kClosingUs     = 3 * kSecond;
constexpr uint32_t kRetryUs       = kSecond / 2;
constexpr uint32_t kPlainUs       = 2 * kSecond;
constexpr uint32_t kAgainUs       = 4 * kSecond;
constexpr uint8_t kAsks           = 3;
constexpr uint32_t kBackgroundUs  = kSecond;
constexpr uint32_t kShutLinksUs   = kSecond * 3 / 10;
constexpr uint32_t kShutRestUs    = kSecond / 20;
constexpr uint8_t kMisses         = 3;
constexpr uint32_t kRestUs        = 60 * kSecond;
constexpr uint8_t kWrongCode      = 0x3d; // разрыв: пакет не расшифрован, ключ другой

// Отказ из-за ключа; прочие состояния - обрыв связи.
Fault key_fault(uint8_t status) {
    constexpr uint8_t kWrongKey = 0x05, kNoKey = 0x06, kNotAllowed = 0x18;
    return status == kWrongKey || status == kNoKey || status == kNotAllowed || status == kWrongCode ? Fault::Pairing : Fault::Lost;
}

// Мышь старого сопряжения, с кодом 0000: ключ между подключениями хранят не
// все (RAPOO BT3.0) - на проверку отвечают отказом, а каналы открывают без
// неё. Подделавший адрес клавиш не нажмёт: роль - из записи сопряжённого.
bool keyless(const Bond& b) {
    constexpr uint8_t kCombination = 0; // ключ старого сопряжения, по коду
    return b.key_type == kCombination && static_cast<DeviceKind>(b.kind) == DeviceKind::Mouse;
}

} // namespace

const char* fault_name(Fault f) {
    static const char* const kNames[] = {"none", "no answer", "refused", "pairing failed", "no HID service", "link lost", "too many links", "no room"};
    return kNames[static_cast<uint8_t>(f)];
}

void Host::start(const HostPort& port, BondStore& bonds, uint32_t now_us) {
    new (this) Host{};
    port_      = port;
    bonds_     = &bonds;
    now_us_    = now_us;
    disc_.link = rx_link_ = kNobody;
    HciPort h;
    h.self    = this;
    h.command = [](void* s, const uint8_t* p, uint32_t n) { return static_cast<Host*>(s)->port_.command(static_cast<Host*>(s)->port_.self, p, n); };
    h.ready   = [](void* s, bool ok, uint16_t op) {
        Host& o = *static_cast<Host*>(s);
        if (!ok) o.drop_links();
        o.port_.ready(o.port_.self, ok, op);
    };
    h.refused = [](void*, uint16_t op, uint8_t status) {
        if (status == Hci::kNoReply) {
            debug_logf("bt: command %04X has no answer, going on without it\n", op);
        } else {
            debug_logf("bt: command %04X refused, status %02X\n", op, status);
        }
    };
    h.search_end = [](void* s) { static_cast<Host*>(s)->port_.search_end(static_cast<Host*>(s)->port_.self); };
    h.done       = [](void* s, uint16_t op, uint8_t status, const uint8_t* p, uint32_t n) { static_cast<Host*>(s)->done(op, status, p, n); };
    h.event      = [](void* s, uint8_t code, const uint8_t* p, uint32_t n) { static_cast<Host*>(s)->event(code, p, n); };
    hci_.start(h, now_us);
}

void Host::stop() {
    if (bonds_ == nullptr) return; // не запускался
    hci_.stop();
    drop_links();
}

// Адаптера нет или он молчит: клавиши отпущены, соединений не осталось.
void Host::drop_links() {
    for (Link& l : link_) {
        if (l.stage != Stage::Free) free_link(l);
    }
    if (step_ != Step::Idle) attempt_fail(Fault::Lost);
}

// --- Отправка ---

bool Host::command(uint16_t opcode, const uint8_t* p, uint32_t n) {
    if (hci_.queue(opcode, p, n)) return true;
    debug_logf("bt: command %04X dropped, the queue is full\n", opcode);
    return false;
}

bool Host::command_handle(uint16_t opcode, uint16_t handle, uint8_t extra, bool has_extra) {
    uint8_t d[3];
    put16(d, handle);
    d[2] = extra;
    return command(opcode, d, has_extra ? 3 : 2);
}

void Host::send(Link& l, uint16_t cid, const uint8_t* p, uint32_t n) {
    if (sends_ == kSends || n > kSendBytes) {
        ++lost_sends_;
        return;
    }
    Send& s  = send_[(send_at_ + sends_++) % kSends];
    s.handle = l.handle;
    s.le     = l.le;
    s.bytes  = static_cast<uint8_t>(8u + n);
    // Разряды 12-13 - начало кадра: у LE 0, у Classic 2.
    put16(s.data, l.handle | (l.le ? 0u : 0x2000u));
    put16(s.data + 2, 4u + n);
    put16(s.data + 4, n);
    put16(s.data + 6, cid);
    std::memcpy(s.data + 8, p, n);
}

// Пакет уходит, пока в буфере адаптера есть место.
void Host::send_step() {
    const AdapterInfo& a = hci_.info();
    while (sends_ != 0) {
        Send& s = send_[send_at_];
        if (Link* const l = by_handle(s.handle); l != nullptr) {
            const bool shared = a.le_packets == 0;
            uint32_t busy     = 0;
            for (const Link& o : link_) {
                if (o.stage != Stage::Free && (shared || o.le == s.le)) busy += o.in_flight;
            }
            if (busy >= (s.le && !shared ? a.le_packets : a.acl_packets)) return;
            if (!port_.data(port_.self, s.data, s.bytes)) return;
            ++l->in_flight;
        }
        send_at_ = static_cast<uint8_t>((send_at_ + 1u) % kSends);
        --sends_;
    }
}

// --- Приём данных ---

// Заголовок 4 байта - соединение и длина, за ним кусок кадра L2CAP. Каждый
// пакет данных начинается с нового обмена USB: остаток после него лишний.
void Host::data_packet(const uint8_t* p, uint32_t n, uint32_t packet_bytes) {
    const uint32_t whole = n;
    while (n != 0) {
        if (head_bytes_ < sizeof(head_)) {
            head_[head_bytes_++] = *p++;
            --n;
            if (head_bytes_ < sizeof(head_)) continue;
            left_         = get16(head_ + 2);
            Link* const l = by_handle(get16(head_) & 0x0fffu);
            rx_link_      = l != nullptr ? static_cast<uint8_t>(index(*l)) : kNobody;
            if (l == nullptr) ++strange_;
            if (l != nullptr && (head_[1] >> 4 & 3u) != 1u) l->rx_bytes = 0; // начало кадра
        } else {
            const uint32_t take = n < left_ ? n : left_;
            if (rx_link_ != kNobody) {
                Link& l             = link_[rx_link_];
                const uint32_t room = l.rx_bytes < sizeof(l.rx) ? sizeof(l.rx) - l.rx_bytes : 0;
                std::memcpy(l.rx + l.rx_bytes, p, take < room ? take : room);
                l.rx_bytes += take;
            }
            left_ -= take;
            p     += take;
            n     -= take;
        }
        if (head_bytes_ < sizeof(head_) || left_ != 0) continue;
        head_bytes_ = 0;
        if (rx_link_ != kNobody) {
            Link& l = link_[rx_link_];
            if (l.stage != Stage::Free && l.rx_bytes >= kFrameBytes && l.rx_bytes >= kFrameBytes + get16(l.rx)) {
                const uint32_t bytes = get16(l.rx);
                l.rx_bytes           = 0;
                if (bytes <= kMtu) {
                    frame(l, get16(l.rx + 2), l.rx + kFrameBytes, bytes);
                } else {
                    ++broken_;
                }
            }
        }
        return;
    }
    if (whole < packet_bytes && head_bytes_ != 0) {
        ++broken_;
        head_bytes_ = 0;
    }
}

void Host::frame(Link& l, uint16_t cid, const uint8_t* p, uint32_t n) {
    if (l.stage == Stage::Closing) return;
    if (l.le) {
        if (cid == kCidAtt) le_att(l, p, n);
        if (cid == kCidSmp) le_smp(l, p, n);
        if (cid == kCidLeSignal) le_signal(l, p, n);
    } else if (cid == kCidSignal) {
        classic_signal(l, p, n);
    } else if (cid >= kFirstCid && cid < kFirstCid + kChannels) {
        classic_frame(l, static_cast<Service>(cid - kFirstCid), p, n);
    }
}

// --- Соединения ---

Host::Link* Host::by_handle(uint16_t handle) {
    for (Link& l : link_) {
        if (l.stage != Stage::Free && l.handle == handle) return &l;
    }
    return nullptr;
}

Host::Link* Host::by_addr(const uint8_t* addr, bool le) {
    for (Link& l : link_) {
        if (l.stage != Stage::Free && l.le == le && std::memcmp(l.addr, addr, 6) == 0) return &l;
    }
    return nullptr;
}

const Host::Link* Host::by_bond(const Bond& b) const {
    return (b.flags & kBondUsed) == 0 ? nullptr : const_cast<Host*>(this)->by_addr(b.addr, (b.flags & kBondLe) != 0);
}

Bond* Host::bond_for(const uint8_t* addr, bool le) {
    for (Bond& b : bonds_->bond) {
        if ((b.flags & kBondUsed) != 0 && ((b.flags & kBondLe) != 0) == le && std::memcmp(b.addr, addr, 6) == 0) return &b;
    }
    return nullptr;
}

bool Host::connected(uint32_t bond) const {
    const Link* const l = bonds_ != nullptr && bond < kBonds ? by_bond(bonds_->bond[bond]) : nullptr;
    return l != nullptr && l->stage == Stage::Ready;
}

uint32_t Host::bond_of(uint32_t link) const {
    uint32_t i = 0;
    while (i < kBonds && (link >= kLinks || by_bond(bonds_->bond[i]) != &link_[link])) {
        ++i;
    }
    return i;
}

bool Host::is_attempt(const Link& l) const {
    return step_ == Step::Link && l.le == target_.le && std::memcmp(l.addr, target_.addr, 6) == 0;
}

void Host::stage(Link& l, Stage s) {
    l.stage    = s;
    l.since_us = now_us_;
}

void Host::connected_event(uint8_t status, uint16_t handle, const uint8_t* addr, bool le, uint8_t addr_type) {
    // При неудаче LE адреса в событии нет.
    const bool mine = step_ == Step::Page && target_.le == le && ((le && status != 0) || std::memcmp(addr, target_.addr, 6) == 0);
    if (le) {
        le_    = Le::None;
        le_us_ = now_us_;
    }
    if (status != 0) {
        if (mine) attempt_fail(status == kPageTimeout ? Fault::NoAnswer : Fault::Refused);
        return;
    }
    // Событие об обрыве прежнего соединения пропало.
    for (Link* const old : {by_handle(handle), by_addr(addr, le)}) {
        if (old != nullptr && old->stage != Stage::Free) free_link(*old);
    }
    Link* l = nullptr;
    for (Link& o : link_) {
        if (l == nullptr && o.stage == Stage::Free) l = &o;
    }
    const Bond* const bond = bond_for(addr, le);
    if (l == nullptr || (bond == nullptr && !(mine && attempt_pairs_))) {
        command_handle(kDisconnect, handle, kReasonUser, true);
        if (mine) attempt_fail(Fault::Busy);
        return;
    }
    new (l) Link{};
    l->le        = le;
    l->ours      = mine;
    l->addr_type = addr_type;
    l->handle    = handle;
    std::memcpy(l->addr, addr, 6);
    stage(*l, Stage::Secure);
    debug_logf("bt: link %" PRIu32 " up, %s %02X:%02X:%02X:%02X:%02X:%02X, handle %u%s\n", index(*l), le ? "LE" : "Classic", addr[5], addr[4], addr[3], addr[2],
               addr[1], addr[0], handle, mine ? "" : ", by the device");
    if (mine) {
        step_          = Step::Link;
        attempt_.phase = attempt_pairs_ ? Phase::Pairing : Phase::Opening;
    }
    if (!le && !(mine && attempt_pairs_) && keyless(*bond)) {
        l->plain = true;
    } else if (!le) {
        // Вызвавшее устройство само меняет роли и проверяет ключ: просьба
        // посреди этого у Barrot остаётся без ответа.
        l->retry = !mine;
        if (mine) command_handle(kAuthenticate, handle, 0, false);
    } else if (mine && attempt_pairs_) {
        le_pair(*l);
    } else {
        le_encrypt(*l, bond->key, bond->rand, bond->ediv);
    }
}

void Host::encryption_event(uint8_t status, uint16_t handle, bool on) {
    Link* const l = by_handle(handle);
    if (l == nullptr || l->stage == Stage::Closing) return;
    if (status != 0) {
        debug_logf("bt: link %" PRIu32 " encryption status %02X\n", index(*l), status);
        fail(*l, key_fault(status));
        return;
    }
    l->encrypted = on;
    if (!on) return;
    if (l->stage == Stage::Secure) secured(*l);
}

void Host::secured(Link& l) {
    if (is_attempt(l) && attempt_pairs_) {
        attempt_.phase = Phase::Opening;
        // У LE ключ приходит после включения шифра.
        if (l.le && fresh_.flags == 0) {
            stage(l, Stage::Keys);
            return;
        }
    }
    stage(l, Stage::Wait);
}

// Описание прочитано: дескриптор отчётов - устройствам ввода.
void Host::described(Link& l, const uint8_t* desc, uint32_t n) {
    HidInfo info{};
    std::memcpy(info.addr, l.addr, 6);
    info.vid               = l.vid;
    info.pid               = l.pid;
    const Bond* const bond = bond_for(l.addr, l.le);
    info.kind              = is_attempt(l) ? target_.kind : bond != nullptr ? static_cast<DeviceKind>(bond->kind) : DeviceKind::Hid;
    l.open                 = n != 0 && port_.hid_open(port_.self, index(l), info, desc, n);
    if (!l.open) fail(l, Fault::NoHid);
}

void Host::finish(Link& l) {
    if (is_attempt(l)) {
        bond_store(l);
        attempt_.phase = Phase::Done;
        step_          = Step::Idle;
    }
    if (const Bond* const b = bond_for(l.addr, l.le); b != nullptr) misses_[b - bonds_->bond] = 0;
    stage(l, Stage::Ready);
    // Обрыв через 4 с, как у LE, а не через 20: клавиша пропавшего устройства
    // держится до обрыва.
    if (!l.le) {
        uint8_t d[4];
        put16(d, l.handle);
        put16(d + 2, 0x1900);
        command(kWriteLinkTimeout, d, sizeof(d));
    }
    debug_logf("bt: link %" PRIu32 " ready, VID:PID %04x:%04x\n", index(l), l.vid, l.pid);
}

void Host::bond_store(const Link& l) {
    Bond* b = bond_for(l.addr, l.le);
    if (!attempt_pairs_) return;
    for (Bond& o : bonds_->bond) {
        if (b == nullptr && (o.flags & kBondUsed) == 0) b = &o;
    }
    if (b == nullptr) return; // место проверено в connect
    if ((b->flags & kBondUsed) == 0) bonds_->erase(static_cast<uint32_t>(b - bonds_->bond));
    *b       = fresh_;
    b->flags = static_cast<uint8_t>(kBondUsed | (l.le ? kBondLe : 0u) | (l.le && l.addr_type != 0 ? kBondRandom : 0u));
    b->kind  = static_cast<uint8_t>(target_.kind);
    std::memcpy(b->addr, l.addr, 6);
    std::memcpy(b->name, target_.name, sizeof(b->name) - 1u);
    b->name[sizeof(b->name) - 1u] = 0;
    allow(static_cast<uint32_t>(b - bonds_->bond));
    scan_stale_ = true;
}

void Host::fail(Link& l, Fault f) {
    debug_logf("bt: link %" PRIu32 " fault: %s, stage %u\n", index(l), fault_name(f), static_cast<unsigned>(l.stage));
    if (is_attempt(l)) {
        attempt_fail(f);
    } else if (const Bond* const b = bond_for(l.addr, l.le); b != nullptr) {
        // Отказ повторялся бы по кругу. Ключ не подошёл - минуту само не
        // подключается: чужой с тем же адресом настоящее устройство насовсем
        // не выключит. Описание не прочиталось трижды - не подключается
        // совсем. Обрыв связи не считается: у мыши RAPOO он бывает и подряд.
        const uint32_t i = static_cast<uint32_t>(b - bonds_->bond);
        if (f == Fault::Pairing) {
            rest_    |= static_cast<uint8_t>(1u << i);
            rest_us_  = now_us_;
        } else if (f != Fault::Lost && ++misses_[i] >= kMisses) {
            held_ |= static_cast<uint8_t>(1u << i);
        }
    }
    close(l);
}

void Host::close(Link& l) {
    if (l.stage == Stage::Closing || l.stage == Stage::Free) return;
    if (l.open) port_.hid_close(port_.self, index(l));
    l.open = false;
    if (disc_.link == index(l)) disc_.link = kNobody;
    command_handle(kDisconnect, l.handle, kReasonUser, true);
    stage(l, Stage::Closing);
}

void Host::free_link(Link& l) {
    if (is_attempt(l)) attempt_fail(Fault::Lost);
    if (l.open) port_.hid_close(port_.self, index(l));
    l.open = false;
    if (disc_.link == index(l)) disc_.link = kNobody;
    if (rx_link_ == index(l)) rx_link_ = kNobody;
    l.stage = Stage::Free;
}

void Host::link_step(Link& l) {
    const uint32_t passed = now_us_ - l.since_us;
    switch (l.stage) {
        case Stage::Secure:
            if (l.plain) {
                // Каналы мышь открывает до описания: занятая им, не откроет.
                if (l.ours || classic_open(l) || passed >= kPlainUs) secured(l);
                break;
            }
            if (l.retry && passed >= kRetryUs) {
                l.retry = false;
                command_handle(kAuthenticate, l.handle, 0, false);
            }
            // Новое сопряжение ждёт человека, известному ключу хватает секунды.
            if (!l.le && !(is_attempt(l) && attempt_pairs_) && passed >= kAgainUs) {
                if (++l.asks == kAsks) {
                    fail(l, Fault::Lost);
                    break;
                }
                debug_logf("bt: link %" PRIu32 " key check has no answer, asking again\n", index(l));
                l.retry = true;
                stage(l, Stage::Secure);
            }
            if (passed >= (attempt_.phase == Phase::Passkey && is_attempt(l) ? kPasskeyUs : kSecureUs)) {
                fail(l, is_attempt(l) ? Fault::Pairing : Fault::Lost);
            }
            break;
        case Stage::Keys:
            if (passed >= kKeysUs) fail(l, Fault::Pairing);
            break;
        case Stage::Wait:
            if (passed >= kWaitUs) fail(l, Fault::NoHid);
            break;
        case Stage::Discover:
            if (passed >= kDiscoverUs) fail(l, Fault::NoHid);
            break;
        case Stage::Channels:
            classic_channels(l);
            if (passed >= kChannelsUs) fail(l, Fault::NoHid);
            break;
        case Stage::Closing:
            if (passed >= kClosingUs) free_link(l);
            break;
        default:
            break;
    }
}

// --- Подключение по слову пользователя ---

bool Host::connect(const Device& d) {
    if (!hci_.ready() || step_ != Step::Idle || by_addr(d.addr, d.le) != nullptr) return false;
    attempt_  = Attempt{};
    bool room = bond_for(d.addr, d.le) != nullptr;
    for (const Bond& b : bonds_->bond) {
        room |= (b.flags & kBondUsed) == 0;
    }
    if (!room) {
        attempt_fail(Fault::Full);
        return true;
    }
    target_        = d;
    fresh_         = Bond{};
    attempt_pairs_ = true;
    attempt_.phase = Phase::Connecting;
    step_          = Step::Prepare;
    return true;
}

bool Host::connect_bond(uint32_t i) {
    if (!hci_.ready() || step_ != Step::Idle || i >= kBonds) return false;
    const Bond& b = bonds_->bond[i];
    if ((b.flags & kBondUsed) == 0 || by_bond(b) != nullptr) return false;
    attempt_   = Attempt{};
    target_    = Device{};
    target_.le = (b.flags & kBondLe) != 0;
    std::memcpy(target_.addr, b.addr, 6);
    target_.addr_type = (b.flags & kBondRandom) != 0 ? 1 : 0;
    target_.page_scan = 1;
    std::memcpy(target_.name, b.name, sizeof(b.name));
    target_.kind = static_cast<DeviceKind>(b.kind);
    allow(i);
    attempt_pairs_ = false;
    attempt_.phase = Phase::Connecting;
    step_          = Step::Prepare;
    return true;
}

void Host::cancel() {
    if (step_ == Step::Page) {
        if (target_.le) {
            le_cancel();
        } else {
            command(kCancelConnection, target_.addr, 6);
        }
    }
    Link* const l = step_ == Step::Link ? by_addr(target_.addr, target_.le) : nullptr;
    step_         = Step::Idle;
    attempt_      = Attempt{};
    if (l != nullptr) close(*l);
}

// Ожидание соединения LE снято; событие об этом приходит следом, пропало -
// срок в step().
void Host::le_cancel() {
    command(kLeCreateCancel);
    le_    = Le::Cancel;
    le_us_ = now_us_;
}

void Host::allow(uint32_t i) {
    held_ &= static_cast<uint8_t>(~(1u << i));
    rest_ &= static_cast<uint8_t>(~(1u << i));
}

void Host::attempt_fail(Fault f) {
    attempt_.phase = Phase::Failed;
    attempt_.fault = f;
    step_          = Step::Idle;
    debug_logf("bt: connection failed: %s\n", fault_name(f));
}

void Host::attempt_step() {
    switch (step_) {
        case Step::Prepare:
            // Поиск и фоновое ожидание LE соединению мешают.
            search_wanted_ = false;
            if (hci_.searching()) {
                hci_.stop_search();
                return;
            }
            if (le_ == Le::Background) le_cancel();
            if (le_ != Le::None || !hci_.queue_empty()) return;
            if (target_.le) {
                // Опрос без перерывов (10 мс из 10), интервал соединения 7.5-15 мс,
                // обрыв через 4 с.
                uint8_t d[25] = {0x10, 0, 0x10, 0, 0, target_.addr_type, 0, 0, 0, 0, 0, 0, 0, 6, 0, 12, 0, 0, 0, 0x90, 1};
                std::memcpy(d + 6, target_.addr, 6);
                command(kLeCreate, d, sizeof(d));
                le_ = Le::Target;
            } else {
                // Пакеты DM1-DH5, смена ролей разрешена.
                uint8_t d[13] = {0, 0, 0, 0, 0, 0, 0x18, 0xcc, target_.page_scan, 0, 0, 0, 1};
                std::memcpy(d, target_.addr, 6);
                put16(d + 10, target_.clock_offset);
                command(kCreateConnection, d, sizeof(d));
            }
            step_       = Step::Page;
            attempt_us_ = now_us_;
            break;
        case Step::Page:
            if (now_us_ - attempt_us_ < (target_.le ? kLePageUs : kPageUs)) return;
            cancel();
            attempt_fail(Fault::NoAnswer);
            break;
        case Step::Link:
            if (by_addr(target_.addr, target_.le) == nullptr) attempt_fail(Fault::Lost);
            break;
        default:
            break;
    }
}

// --- Сопряжённые: подключаются сами, когда проснутся ---

// LE: устройство рассылает рекламу, адаптер соединяется с любым из списка.
void Host::background_step() {
    const bool wait = step_ == Step::Prepare || step_ == Step::Page || search_wanted_ || hci_.searching();
    if (le_ == Le::Background && (scan_stale_ || search_wanted_)) le_cancel();
    if (le_ != Le::None || wait || !hci_.info().le || !hci_.queue_empty() || now_us_ - le_us_ < kBackgroundUs) return;
    scan_stale_ = false;
    bool room   = false;
    for (const Link& l : link_) {
        room |= l.stage == Stage::Free;
    }
    uint32_t count = 0;
    for (uint32_t i = 0; room && i < kBonds; ++i) {
        const Bond& b = bonds_->bond[i];
        if ((b.flags & kBondLe) == 0 || barred(i) || by_bond(b) != nullptr) continue;
        if (count++ == 0) command(kLeListClear);
        uint8_t d[7] = {static_cast<uint8_t>((b.flags & kBondRandom) != 0 ? 1 : 0)};
        std::memcpy(d + 1, b.addr, 6);
        command(kLeListAdd, d, sizeof(d));
    }
    if (count == 0) return;
    // Опрос 30 мс из 60: остальное - соединениям Classic.
    static constexpr uint8_t kParams[25] = {0x60, 0, 0x30, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 6, 0, 12, 0, 0, 0, 0x90, 1};
    command(kLeCreate, kParams, sizeof(kParams));
    le_ = Le::Background;
}

// Classic: устройство вызывает само, адаптеру велено слушать вызовы.
void Host::page_scan() {
    bool want = false;
    for (uint32_t i = 0; i < kBonds; ++i) {
        const Bond& b  = bonds_->bond[i];
        want          |= (b.flags & (kBondUsed | kBondLe)) == kBondUsed && !barred(i);
    }
    if (want == page_scan_on_ || !hci_.queue_empty()) return;
    const uint8_t v = want ? 2 : 0;
    if (command(kWriteScanEnable, &v, 1)) page_scan_on_ = want;
}

void Host::disconnect_bond(uint32_t i) {
    if (bonds_ == nullptr || i >= kBonds) return;
    held_       |= static_cast<uint8_t>(1u << i);
    scan_stale_  = true;
    if (const Link* const l = by_bond(bonds_->bond[i]); l != nullptr) close(link_[index(*l)]);
}

void Host::forget(uint32_t i) {
    if (bonds_ == nullptr || i >= kBonds) return;
    disconnect_bond(i);
    bonds_->erase(i);
    allow(i);
}

bool Host::search() {
    if (!hci_.ready() || step_ != Step::Idle) return false;
    search_wanted_ = !hci_.searching();
    return true;
}

void Host::stop_search() {
    search_wanted_ = false;
    hci_.stop_search();
}

// Перезапуск платы питание адаптера не снимает. Barrot, застигнутый с живыми
// соединениями или посреди сброса (сам сброс - около 0.6 с), после него не
// отвечает на шине.
bool Host::shut_down() {
    if (hci_.starting()) return false; // первой командой у него тоже сброс
    if (!hci_.ready() || shut_ == Shut::Done) return true;
    if (shut_ == Shut::No) {
        bool busy = le_ != Le::None || page_scan_on_ || searching() || step_ != Step::Idle || !hci_.queue_empty();
        for (const Link& l : link_) {
            busy |= l.stage != Stage::Free;
        }
        shut_ = busy ? Shut::Links : Shut::Done;
        if (!busy) return true;
        shut_us_ = now_us_;
        hci_.stop_search();
        for (Link& l : link_) {
            close(l);
        }
    }
    return false;
}

void Host::shut_step() {
    if (shut_ == Shut::Quiet && now_us_ - shut_us_ >= kShutRestUs) shut_ = Shut::Done;
    if (shut_ != Shut::Links) return;
    bool links = false;
    for (const Link& l : link_) {
        links |= l.stage != Stage::Free;
    }
    if (links && now_us_ - shut_us_ < kShutLinksUs) return;
    if (command(kReset)) shut_ = Shut::Reset;
}

void Host::step(uint32_t now_us) {
    now_us_ = now_us;
    hci_.step(now_us);
    if (!hci_.ready()) return;
    if (shut_ != Shut::No) {
        shut_step();
        return;
    }
    if (rest_ != 0 && now_us - rest_us_ >= kRestUs) {
        rest_       = 0;
        scan_stale_ = true;
    }
    if (le_ == Le::Cancel && now_us - le_us_ >= kClosingUs) {
        debug_log("bt: no event for the cancelled LE connection\n");
        le_    = Le::None;
        le_us_ = now_us;
    }
    for (Link& l : link_) {
        if (l.stage != Stage::Free) link_step(l);
    }
    for (Link& l : link_) {
        if (disc_.link != kNobody || l.stage != Stage::Wait) continue;
        disc_.link  = static_cast<uint8_t>(index(l));
        disc_.bytes = 0;
        stage(l, Stage::Discover);
        l.le ? le_describe(l) : classic_describe(l);
    }
    attempt_step();
    background_step();
    page_scan();
    if (search_wanted_ && le_ == Le::None && hci_.search()) search_wanted_ = false;
    send_step();
}

// --- Ответы адаптера ---

void Host::done(uint16_t opcode, uint8_t status, const uint8_t*, uint32_t) {
    if (opcode == kReset) {
        debug_logf("bt: adapter reset before the restart, status %02X, took %" PRIu32 " ms\n", status, (now_us_ - shut_us_) / 1000u);
        shut_    = Shut::Quiet;
        shut_us_ = now_us_;
    }
    if (status == 0) return;
    // Отменять нечего: соединение уже есть или отказано раньше.
    const bool late = opcode == kLeCreateCancel || opcode == kCancelConnection || opcode == kDisconnect;
    if (!late) debug_logf("bt: command %04X refused, status %02X\n", opcode, status);
    if (opcode == kLeCreateCancel && le_ == Le::Cancel) le_ = Le::None;
    if (opcode == kCreateConnection && step_ == Step::Page && !target_.le) attempt_fail(Fault::Refused);
    if (opcode == kLeCreate) {
        if (le_ == Le::Target && step_ == Step::Page) attempt_fail(Fault::Refused);
        le_    = Le::None;
        le_us_ = now_us_;
    }
}

void Host::event(uint8_t code, const uint8_t* p, uint32_t n) {
    switch (code) {
        case kEvConnected:
            if (n >= 11u && p[9] == kAclLink) connected_event(p[0], get16(p + 1) & 0x0fffu, p + 3, false, 0);
            break;
        case kEvRequest: {
            if (n < 10u) break;
            const Bond* const b = bond_for(p, false);
            const bool take     = shut_ == Shut::No && b != nullptr && p[9] == kAclLink && !barred(static_cast<uint32_t>(b - bonds_->bond));
            uint8_t d[7];
            std::memcpy(d, p, 6);
            d[6] = take ? 0 : 0x0f; // стать ведущим; отказ - чужой адрес
            command(take ? kAcceptConnection : kRejectConnection, d, sizeof(d));
            break;
        }
        case kEvDisconnected:
            if (n < 4u) break;
            if (Link* const l = by_handle(get16(p + 1) & 0x0fffu); l != nullptr && p[0] == 0) {
                debug_logf("bt: link %" PRIu32 " down, reason %02X\n", index(*l), p[3]);
                if (p[3] == kWrongCode && l->stage < Stage::Ready) fail(*l, Fault::Pairing);
                free_link(*l);
            }
            break;
        case kEvAuthenticated:
            if (n < 3u) break;
            if (Link* const l = by_handle(get16(p + 1) & 0x0fffu); l != nullptr && l->stage == Stage::Secure) {
                if (p[0] == 0) {
                    if (!l->encrypted) command_handle(kEncrypt, l->handle, 1, true);
                } else if (p[0] == kCollision || p[0] == kCollisionOther) {
                    l->retry = true;
                    stage(*l, Stage::Secure);
                } else {
                    debug_logf("bt: link %" PRIu32 " authentication status %02X\n", index(*l), p[0]);
                    fail(*l, is_attempt(*l) && attempt_pairs_ ? Fault::Pairing : key_fault(p[0]));
                }
            }
            break;
        case kEvEncryption:
            if (n >= 4u) encryption_event(p[0], get16(p + 1) & 0x0fffu, p[3] != 0);
            break;
        case kEvKeyRefresh:
            if (n >= 3u) encryption_event(p[0], get16(p + 1) & 0x0fffu, true);
            break;
        case kEvPacketsDone:
            for (uint32_t i = 0; n != 0 && i < p[0] && 5u + i * 4u <= n; ++i) {
                Link* const l        = by_handle(get16(p + 1 + i * 4u) & 0x0fffu);
                const uint32_t count = get16(p + 3 + i * 4u);
                if (l != nullptr) l->in_flight = static_cast<uint8_t>(count < l->in_flight ? l->in_flight - count : 0);
            }
            break;
        case kEvLe:
            // Состояние, соединение, роль, вид адреса, адрес.
            if (n >= 12u && p[0] == kLeConnected) connected_event(p[1], get16(p + 2) & 0x0fffu, p + 6, true, p[5]);
            break;
        default:
            classic_pairing(code, p, n);
            break;
    }
}

} // namespace net::bt
