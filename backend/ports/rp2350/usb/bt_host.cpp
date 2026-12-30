// SPDX-License-Identifier: MIT

#include "usb/bt_host.h"

#include <cinttypes>
#include <cstring>
#include <new>

#include "tusb.h"
// После tusb.h: сам он конфигурацию стека не подключает.
#include "host/usbh_pvt.h"

#include "pico/rand.h"

#include "platform/bluetooth.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "devices/hid/fkey_map.h"
#include "devices/hid/logitech_fn.h"
#include "net/bt/host.h"
#include "machine/config/config_store.h"

#include "usb/usb_internal.h"

namespace rp2350::usb {
namespace {

constexpr uint8_t kClassWireless = 0xe0;
constexpr uint8_t kClassVendor   = 0xff; // у части Broadcom, подкласс и протокол те же
constexpr uint8_t kSubRf         = 0x01;
constexpr uint8_t kProtoHci      = 0x01;
constexpr uint16_t kRealtek      = 0x005d; // изготовитель чипа по списку Bluetooth SIG
constexpr uint8_t kEventBytes    = 64;
constexpr uint8_t kCommandBytes  = 40;
constexpr uint8_t kDataBytes     = 64;
// Молчащий адаптер подключается заново, со сбросом порта.
constexpr uint8_t kReviveMax      = 3;
constexpr uint32_t kReviveAfterUs = 1000000;

struct Memory {
    net::bt::Host host;
    net::bt::BondStore bonds;
    devices::hid::LogitechFn fn[net::bt::kLinks];
    devices::hid::FKeyRemap remap[net::bt::kLinks];
    devices::hid::FKeySetup fkeys;
    uint8_t fkeys_link;
};
static_assert(sizeof(net::bt::BondStore) == machine::config::kBtStoreBytes, "the settings keep the bonds byte for byte");
static_assert(net::bt::kTopKeys == devices::hid::kFKeys && platform::kBtFKeys == devices::hid::kFKeys, "one top row for all");
static_assert(net::bt::kBonds == platform::kBtSavedMax && net::bt::kLinks <= kHidRemotes, "the bonds and the links fit their users");

Memory* s_mem           = nullptr;
bool s_silent           = false; // адаптер не отвечает на команды
uint32_t s_silent_us    = 0;
uint8_t s_revived       = 0; // сбросов порта подряд, после которых адаптер не ответил
uint8_t s_addr          = 0; // 0 - адаптера нет
uint8_t s_itf           = 0;
uint8_t s_ep_event      = 0;
uint8_t s_ep_bytes      = 0;
uint32_t s_event_errors = 0; // пакетов событий, пришедших с ошибкой обмена
uint8_t s_ep_in         = 0; // данные; 0 - у адаптера их нет
uint8_t s_ep_out        = 0;
bool s_command_busy     = false;
// В SRAM: их читает и пишет прерывание контроллера USB.
CFG_TUH_MEM_SECTION CFG_TUH_MEM_ALIGN uint8_t s_event[kEventBytes];
CFG_TUH_MEM_SECTION CFG_TUH_MEM_ALIGN uint8_t s_command[kCommandBytes];
CFG_TUH_MEM_SECTION CFG_TUH_MEM_ALIGN uint8_t s_data_in[kDataBytes];
CFG_TUH_MEM_SECTION CFG_TUH_MEM_ALIGN uint8_t s_data_out[kDataBytes];

bool transfer(uint8_t ep, uint8_t* p, uint16_t n) {
    if (!usbh_edpt_claim(s_addr, ep)) return false;
    if (usbh_edpt_xfer(s_addr, ep, p, n)) return true;
    usbh_edpt_release(s_addr, ep);
    return false;
}

bool arm_event() {
    return transfer(s_ep_event, s_event, s_ep_bytes);
}

bool arm_data() {
    return transfer(s_ep_in, s_data_in, kDataBytes);
}

bool send_data(void*, const uint8_t* p, uint32_t n) {
    if (n > kDataBytes || usbh_edpt_busy(s_addr, s_ep_out)) return false;
    std::memcpy(s_data_out, p, n);
    return transfer(s_ep_out, s_data_out, static_cast<uint16_t>(n));
}

void random_bytes(void*, uint8_t* p, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        p[i] = static_cast<uint8_t>(get_rand_32());
    }
}

// Вид из класса устройства - как протокол интерфейса HID: у клавиатур с
// медиаклавишами первой в дескрипторе бывает не клавиатура.
bool hid_open(void*, uint32_t link, const net::bt::HidInfo& info, const uint8_t* desc, uint32_t n) {
    using net::bt::DeviceKind;
    const bool keyboard = info.kind == DeviceKind::Keyboard || info.kind == DeviceKind::KeyboardMouse;
    const uint8_t proto = keyboard ? HID_ITF_PROTOCOL_KEYBOARD : info.kind == DeviceKind::Mouse ? HID_ITF_PROTOCOL_MOUSE : HID_ITF_PROTOCOL_NONE;
    if (!hid_remote_open(static_cast<uint8_t>(link), proto, info.vid, info.pid, desc, static_cast<uint16_t>(n))) return false;
    s_mem->remap[link].reset();
    if (keyboard) s_mem->fn[link].start(info.vid, platform::mono_us());
    return true;
}

// Нажаты все двенадцать - раскладка в запись сопряжённого.
void fkeys_store() {
    const uint32_t bond = s_mem->host.bond_of(s_mem->fkeys_link);
    if (s_mem->fkeys.done() && bond < net::bt::kBonds) std::memcpy(s_mem->bonds.top[bond], s_mem->fkeys.codes(), sizeof(s_mem->bonds.top[bond]));
}

void hid_report(void*, uint32_t link, const uint8_t* p, uint32_t n) {
    s_mem->fn[link].report(p, n);
    const devices::hid::ReportMap& map = hid_remote_map(static_cast<uint8_t>(link));
    auto len                           = static_cast<uint16_t>(n);
    if (s_mem->fkeys.active() && s_mem->fkeys_link == link) {
        const bool mine = s_mem->fkeys.report(map, p, len);
        fkeys_store();
        if (mine) return;
    } else if (const uint32_t bond = s_mem->host.bond_of(link); bond < net::bt::kBonds) {
        p = s_mem->remap[link].report(map, s_mem->bonds.top[bond], p, len);
    }
    hid_remote_report(static_cast<uint8_t>(link), p, len);
}

void hid_close(void*, uint32_t link) {
    s_mem->fn[link].stop();
    if (s_mem->fkeys_link == link) s_mem->fkeys.stop();
    hid_remote_close(static_cast<uint8_t>(link));
}

void command_done(tuh_xfer_t* x) {
    if (x->daddr != s_addr) return;
    s_command_busy = false;
    if (x->result != XFER_RESULT_SUCCESS) {
        debug_logf("bt: command %02X%02X not taken by the adapter, result %u\n", s_command[1], s_command[0], x->result);
    }
}

bool send_command(void*, const uint8_t* p, uint32_t n) {
    if (s_command_busy || n > kCommandBytes) return false;
    std::memcpy(s_command, p, n);
    const tusb_control_request_t setup = {
        .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_DEVICE, .type = TUSB_REQ_TYPE_CLASS, .direction = TUSB_DIR_OUT},
        .bRequest          = 0,
        .wValue            = 0,
        .wIndex            = 0,
        .wLength           = static_cast<uint16_t>(n),
    };
    tuh_xfer_t x{};
    x.daddr        = s_addr;
    x.setup        = &setup;
    x.buffer       = s_command;
    x.complete_cb  = command_done;
    s_command_busy = tuh_control_xfer(&x);
    return s_command_busy;
}

void ready(void*, bool ok, uint16_t opcode) {
    if (!ok) {
        s_silent    = true;
        s_silent_us = platform::mono_us();
        debug_logf("bt: adapter does not answer command %04X\n", opcode);
    } else {
        s_revived = 0;
    }
    // И у молчащего: пустые поля показывают, докуда дошёл запуск.
    const net::bt::AdapterInfo& i = s_mem->host.hci().info();
    debug_logf("bt: adapter %s, %02X:%02X:%02X:%02X:%02X:%02X, company %04X, HCI %u rev %04X, LMP %04X |%s%s | buffers %u x %u, LE %u x %u\n",
               ok ? "ready" : "silent", i.addr[5], i.addr[4], i.addr[3], i.addr[2], i.addr[1], i.addr[0], i.company, i.hci_version, i.hci_revision,
               i.lmp_subversion, i.classic ? " Classic" : "", i.le ? " LE" : "", i.acl_packets, i.acl_bytes, i.le_packets, i.le_bytes);
    if (i.company == kRealtek) debug_logf("bt: a Realtek chip needs its firmware loaded, the board does not do that\n");
}

void search_end(void*) {
    for (uint32_t i = 0; i < s_mem->host.hci().devices(); ++i) {
        const net::bt::Device& d = s_mem->host.hci().device(i);
        debug_logf("bt: found %s %02X:%02X:%02X:%02X:%02X:%02X/%u, %d dBm, %s, class %06" PRIX32 ", appearance %04X, name \"%s\"\n", d.le ? "LE" : "Classic",
                   d.addr[5], d.addr[4], d.addr[3], d.addr[2], d.addr[1], d.addr[0], d.addr_type, d.rssi, net::bt::kind_name(d.kind), d.cod, d.appearance,
                   d.name);
    }
    debug_logf("bt: search done, devices %" PRIu32 " | broken events %" PRIu32 ", extra bytes %" PRIu32 "\n", s_mem->host.hci().devices(),
               s_mem->host.hci().broken(), s_mem->host.hci().surplus());
}

void drop() {
    s_addr         = 0;
    s_command_busy = false;
    s_silent       = false;
    s_ep_in        = 0;
    s_ep_out       = 0;
    if (s_mem != nullptr) s_mem->host.stop();
}

} // namespace

void bt_attach(void* mem, const uint8_t* saved, uint32_t saved_bytes) {
    static_assert(sizeof(Memory) <= kBtBytes, "bt_attach block");
    if (mem == nullptr) return;
    s_mem = new (mem) Memory{};
    if (saved != nullptr) std::memcpy(static_cast<void*>(&s_mem->bonds), saved, saved_bytes);
}

bool bt_init() {
    drop();
    return true;
}

bool bt_deinit() {
    drop();
    return true;
}

// Интерфейс 0 - команды, события и данные; интерфейс 1 с тем же классом -
// звук, не нужен и отдаётся вместе с первым, чтобы его не искали другие.
// Точки открываются, только когда нашлись все три.
uint16_t bt_open([[maybe_unused]] uint8_t rhport, uint8_t addr, const tusb_desc_interface_t* itf, uint16_t max_len) {
    const auto hci_class = [](const tusb_desc_interface_t* i) {
        return (i->bInterfaceClass == kClassWireless || i->bInterfaceClass == kClassVendor) && i->bInterfaceSubClass == kSubRf &&
               i->bInterfaceProtocol == kProtoHci;
    };
    if (s_mem == nullptr || s_addr != 0 || !hci_class(itf) || itf->bAlternateSetting != 0) return 0;
    const uint8_t* const begin = reinterpret_cast<const uint8_t*>(itf);
    const uint8_t* const end   = begin + max_len;
    const uint8_t* d           = tu_desc_next(begin);

    const tusb_desc_endpoint_t* event = nullptr;
    const tusb_desc_endpoint_t* in    = nullptr;
    const tusb_desc_endpoint_t* out   = nullptr;
    while (tu_desc_in_bounds(d, end) && tu_desc_len(d) != 0) {
        if (tu_desc_type(d) == TUSB_DESC_INTERFACE && !hci_class(reinterpret_cast<const tusb_desc_interface_t*>(d))) break;
        const auto* ep = reinterpret_cast<const tusb_desc_endpoint_t*>(d);
        if (tu_desc_type(d) == TUSB_DESC_ENDPOINT) {
            const bool to_host = tu_edpt_dir(ep->bEndpointAddress) == TUSB_DIR_IN;
            if (event == nullptr && to_host && ep->bmAttributes.xfer == TUSB_XFER_INTERRUPT && tu_edpt_packet_size(ep) <= kEventBytes) event = ep;
            const tusb_desc_endpoint_t*& data = to_host ? in : out;
            if (data == nullptr && ep->bmAttributes.xfer == TUSB_XFER_BULK && tu_edpt_packet_size(ep) == kDataBytes) data = ep;
        }
        d = tu_desc_next(d);
    }
    if (event == nullptr || in == nullptr || out == nullptr) return 0;
    // Приём - как прерывающая точка: на шине это одно и то же, а контроллер
    // на ней не ждёт данных, задерживая обмены флешки.
    tusb_desc_endpoint_t in_as = *in;
    in_as.bmAttributes.xfer    = TUSB_XFER_INTERRUPT;
    in_as.bInterval            = 1;
    if (!tuh_edpt_open(addr, event) || !tuh_edpt_open(addr, &in_as) || !tuh_edpt_open(addr, out)) {
        debug_logf("bt: adapter on device %u, no room for its endpoints\n", addr);
        return 0;
    }
    s_addr     = addr;
    s_itf      = itf->bInterfaceNumber;
    s_ep_event = event->bEndpointAddress;
    s_ep_bytes = static_cast<uint8_t>(tu_edpt_packet_size(event));
    s_ep_in    = in->bEndpointAddress;
    s_ep_out   = out->bEndpointAddress;
    debug_logf("bt: adapter on device %u, interface %u class %02X, events %02X x %u, data %02X %02X\n", addr, s_itf, itf->bInterfaceClass, s_ep_event,
               s_ep_bytes, s_ep_in, s_ep_out);
    return static_cast<uint16_t>(d - begin);
}

bool bt_set_config(uint8_t addr, uint8_t itf_num) {
    usbh_driver_set_config_complete(addr, itf_num);
    if (addr != s_addr || itf_num != s_itf) return true;
    net::bt::HostPort port;
    port.command    = send_command;
    port.data       = send_data;
    port.random     = random_bytes;
    port.ready      = ready;
    port.search_end = search_end;
    port.hid_open   = hid_open;
    port.hid_report = hid_report;
    port.hid_close  = hid_close;
    s_mem->host.start(port, s_mem->bonds, platform::mono_us());
    // Не прошли - подберёт сторож.
    arm_event();
    arm_data();
    return true;
}

bool bt_xfer_cb(uint8_t addr, uint8_t ep, xfer_result_t result, uint32_t bytes) {
    if (addr != s_addr) return false;
    if (ep == s_ep_event) {
        if (result == XFER_RESULT_SUCCESS) {
            s_mem->host.event_packet(s_event, bytes, s_ep_bytes);
        } else {
            ++s_event_errors;
        }
        arm_event();
    } else if (ep == s_ep_in) {
        if (result == XFER_RESULT_SUCCESS) s_mem->host.data_packet(s_data_in, bytes, kDataBytes);
        arm_data();
    } else if (ep == s_ep_out) {
        if (result != XFER_RESULT_SUCCESS) debug_logf("bt: data packet not taken by the adapter, result %u\n", result);
    } else {
        return false;
    }
    return true;
}

void bt_close(uint8_t addr) {
    if (addr == 0 || addr != s_addr) return;
    debug_logf("bt: adapter on device %u detached\n", addr);
    drop();
}

namespace {
void bt_tick(uint32_t now) {
    if (s_addr == 0 || !tuh_mounted(s_addr)) return;
    if (s_silent && s_revived < kReviveMax && now - s_silent_us >= kReviveAfterUs) {
        ++s_revived;
        debug_logf("bt: adapter port reset, attempt %u\n", s_revived);
        usb_reattach(s_addr);
        return;
    }
    if (!usbh_edpt_busy(s_addr, s_ep_event) && arm_event()) ++g_rearms;
    if (!usbh_edpt_busy(s_addr, s_ep_in) && arm_data()) ++g_rearms;
    s_mem->host.step(now);
    for (uint32_t i = 0; i < net::bt::kLinks; ++i) {
        uint8_t ask[devices::hid::LogitechFn::kReportBytes];
        if (s_mem->host.hid_ready(i) && s_mem->fn[i].next(now, ask)) s_mem->host.hid_send(i, ask, sizeof(ask));
    }
}
// Порченое и потерянное - только когда выросло.
void bt_log_health() {
    static uint32_t s_seen = 0;
    if (s_addr == 0) return;
    const net::bt::Host& h = s_mem->host;
    const uint32_t events  = h.hci().broken() + s_event_errors;
    const uint32_t sum     = h.broken() + h.strange() + h.lost_sends() + events;
    if (sum == s_seen) return;
    s_seen = sum;
    debug_logf("bt: broken data %" PRIu32 ", events %" PRIu32 ", data of unknown links %" PRIu32 ", sends lost %" PRIu32 "\n", h.broken(), events, h.strange(),
               h.lost_sends());
}

} // namespace

// Адаптер на шине - концентратор отработал, а ожидаемая клавиатура может
// прийти по Bluetooth. Перезапуск стека выдернул бы адаптер, а посреди
// соединения он после этого зависает до переподключения руками.
bool bt_in_use() {
    return s_addr != 0;
}

const UsbModule kBtModule = {"Bluetooth", nullptr, bt_tick, nullptr, nullptr, bt_in_use, bt_log_health};

} // namespace rp2350::usb

platform::BtAdapter platform::bt_adapter() {
    using namespace rp2350::usb;
    BtAdapter a{};
    if (s_addr == 0) return a;
    const net::bt::AdapterInfo& i = s_mem->host.hci().info();
    a.state = s_silent ? BtState::Silent : s_mem->host.searching() ? BtState::Search : s_mem->host.hci().ready() ? BtState::Ready : BtState::Starting;
    tuh_vid_pid_get(s_addr, &a.vid, &a.pid);
    a.company = i.company;
    a.version = i.hci_version;
    a.classic = i.classic;
    a.le      = i.le;
    return a;
}

bool platform::bt_search() {
    using namespace rp2350::usb;
    return s_addr != 0 && s_mem->host.search();
}

void platform::bt_search_stop() {
    using namespace rp2350::usb;
    if (s_addr != 0) s_mem->host.stop_search();
}

uint32_t platform::bt_device_count() {
    using namespace rp2350::usb;
    return s_addr != 0 ? s_mem->host.hci().devices() : 0;
}

bool platform::bt_device(uint32_t n, BtDevice& out) {
    using net::bt::DeviceKind;
    static_assert(static_cast<uint8_t>(BtKind::Hid) == static_cast<uint8_t>(DeviceKind::Hid), "the kinds go in one order");
    if (n >= bt_device_count()) return false;
    const net::bt::Device& d = rp2350::usb::s_mem->host.hci().device(n);
    for (uint32_t i = 0; i < 6; ++i) {
        out.addr[i] = d.addr[5u - i];
    }
    out.le   = d.le;
    out.kind = static_cast<BtKind>(d.kind);
    out.rssi = d.rssi;
    static_assert(sizeof(out.name) == sizeof(d.name));
    std::memcpy(out.name, d.name, sizeof(out.name));
    out.cod        = d.cod;
    out.appearance = d.appearance;
    return true;
}

bool platform::bt_connect(uint32_t found) {
    using namespace rp2350::usb;
    return found < bt_device_count() && s_mem->host.connect(s_mem->host.hci().device(found));
}

platform::BtAttempt platform::bt_attempt() {
    using net::bt::Phase;
    static_assert(static_cast<uint8_t>(BtPhase::Failed) == static_cast<uint8_t>(Phase::Failed), "the phases go in one order");
    if (rp2350::usb::s_mem == nullptr) return {};
    const net::bt::Host& h    = rp2350::usb::s_mem->host;
    const net::bt::Attempt& a = h.attempt();
    return {static_cast<BtPhase>(a.phase), a.digits, a.passkey, net::bt::fault_name(a.fault), h.pairs(), h.can_pair_again()};
}

void platform::bt_cancel() {
    using namespace rp2350::usb;
    if (s_addr != 0) s_mem->host.cancel();
}

bool platform::bt_pair_again() {
    using namespace rp2350::usb;
    return s_addr != 0 && s_mem->host.pair_again();
}

bool platform::bt_saved(uint32_t i, BtSaved& out) {
    using namespace rp2350::usb;
    if (s_mem == nullptr || i >= net::bt::kBonds) return false;
    const net::bt::Bond& b = s_mem->bonds.bond[i];
    if ((b.flags & net::bt::kBondUsed) == 0) return false;
    out = BtSaved{};
    for (uint32_t k = 0; k < 6; ++k) {
        out.device.addr[k] = b.addr[5u - k];
    }
    out.device.le   = (b.flags & net::bt::kBondLe) != 0;
    out.device.kind = static_cast<BtKind>(b.kind <= static_cast<uint8_t>(BtKind::Hid) ? b.kind : 0);
    static_assert(sizeof(b.name) <= sizeof(out.device.name));
    std::memcpy(out.device.name, b.name, sizeof(b.name) - 1u);
    out.connected = s_addr != 0 && s_mem->host.connected(i);
    return true;
}

bool platform::bt_saved_connect(uint32_t i) {
    using namespace rp2350::usb;
    return s_addr != 0 && s_mem->host.connect_bond(i);
}

void platform::bt_saved_disconnect(uint32_t i) {
    using namespace rp2350::usb;
    if (s_addr != 0) s_mem->host.disconnect_bond(i);
}

// И без адаптера: запись лежит в настройках.
void platform::bt_saved_forget(uint32_t i) {
    using namespace rp2350::usb;
    if (s_mem == nullptr || i >= net::bt::kBonds) return;
    if (s_addr != 0) {
        s_mem->host.forget(i);
    } else {
        s_mem->bonds.erase(i);
    }
}

bool platform::bt_fkeys_start(uint32_t i) {
    using namespace rp2350::usb;
    if (s_addr == 0 || i >= net::bt::kBonds || !s_mem->host.connected(i)) return false;
    uint8_t link = 0;
    while (link < net::bt::kLinks && s_mem->host.bond_of(link) != i) {
        ++link;
    }
    if (link == net::bt::kLinks) return false;
    s_mem->fkeys_link = link;
    s_mem->fkeys.start();
    return true;
}

platform::BtFKeys platform::bt_fkeys() {
    using devices::hid::FKeySetup;
    static_assert(static_cast<uint8_t>(BtFKey::Skipped) == static_cast<uint8_t>(FKeySetup::Key::Skipped) &&
                      static_cast<uint8_t>(BtFKeyNote::Ordinary) == static_cast<uint8_t>(FKeySetup::Note::Ordinary),
                  "the states go in one order");
    BtFKeys r{};
    if (rp2350::usb::s_mem == nullptr) return r;
    const FKeySetup& s = rp2350::usb::s_mem->fkeys;
    r.active           = s.active();
    r.at               = s.at();
    r.note             = static_cast<BtFKeyNote>(s.note());
    for (uint32_t i = 0; i < kBtFKeys; ++i) {
        r.key[i] = static_cast<BtFKey>(s.key(i));
    }
    return r;
}

void platform::bt_fkeys_skip() {
    using namespace rp2350::usb;
    if (s_mem == nullptr) return;
    s_mem->fkeys.skip();
    fkeys_store();
}

void platform::bt_fkeys_stop() {
    if (rp2350::usb::s_mem != nullptr) rp2350::usb::s_mem->fkeys.stop();
}

bool platform::bt_shut_down() {
    using namespace rp2350::usb;
    return s_addr == 0 || s_mem->host.shut_down();
}

const uint8_t* platform::bt_saved_store() {
    using namespace rp2350::usb;
    return s_mem != nullptr ? reinterpret_cast<const uint8_t*>(&s_mem->bonds) : nullptr;
}
