// SPDX-License-Identifier: MIT
// Драйвер класса TinyUSB для геймпадов Xbox по проводу. Отдаётся стеку
// через usbh_app_driver_get_cb и пробуется раньше встроенных; интерфейс
// чужого класса он не берёт.
//
// Xbox 360 (подкласс 93, протокол 1) шлёт пакеты сам. Xbox One и Series
// (GIP, подкласс 71, протокол 208, интерфейс данных 0) молчат, пока не
// получат пакеты запуска. Беспроводной приёмник 360 (протокол 129) не
// берётся: у него свой порядок появления геймпадов.
//
// Пакеты запуска и раскладка - по фактам драйвера Linux xpad; кода оттуда
// здесь нет.

#include "xbox_host.h"

#include <cstring>
#include <iterator>

#include "tusb.h"
// После tusb.h: сам он конфигурацию стека не подключает.
#include "host/usbh_pvt.h"

#include "platform/log.h"
#include "platform/usb_host.h"

#include "devices/hid/pad_layouts.h"

#include "usb_internal.h"

namespace rp2350::usb {
namespace {

using devices::hid::XboxProto;

constexpr uint8_t kSub360   = 0x5d;
constexpr uint8_t kProto360 = 0x01;
constexpr uint8_t kSubOne   = 0x47;
constexpr uint8_t kProtoOne = 0xd0;

constexpr uint8_t kMaxPads  = 2;  // два геймпада разом
constexpr uint16_t kInBytes = 64; // точка IN: 32 у 360, 64 у One
constexpr uint8_t kOutBytes = 16; // длиннее всех исходящих пакетов (13)

// Геймпад - одно устройство с одним интерфейсом данных, поэтому ищется по
// адресу.
struct Pad {
    uint8_t addr; // 0 - место свободно
    uint8_t itf;
    uint8_t ep_in;
    uint8_t ep_out;
    XboxProto proto;
    bool taken;   // держит роль геймпада
    uint8_t slot; // слот геймпада, kPadNoSlot - третий
    bool logged;  // первый пакет с кнопками напечатан
    uint8_t init; // GIP: номер следующего пакета запуска в kGipInit
    uint8_t seq;  // GIP: номер исходящего пакета
};
Pad s_pad[kMaxPads];
CFG_TUH_MEM_SECTION CFG_TUH_MEM_ALIGN uint8_t s_in[kMaxPads][kInBytes];
CFG_TUH_MEM_SECTION CFG_TUH_MEM_ALIGN uint8_t s_out[kMaxPads][kOutBytes];

// Пакеты запуска GIP по порядку; vid 0 - всем, иначе только этой модели.
// Байт 2 - номер пакета, подставляется при отправке. Пропущены пакеты
// отдельных моделей Hori и PowerA - добавлять по журналу, когда такой
// геймпад промолчит.
struct GipInit {
    uint16_t vid;
    uint16_t pid;
    uint8_t len;
    uint8_t data[7];
};
constexpr GipInit kGipInit[] = {
    {0, 0, 5, {0x05, 0x20, 0, 0x01, 0x00}},             // питание
    {0x045e, 0x02ea, 5, {0x05, 0x20, 0, 0x0f, 0x06}},   // One S
    {0x045e, 0x0b00, 5, {0x05, 0x20, 0, 0x0f, 0x06}},   // Elite 2
    {0, 0, 7, {0x0a, 0x20, 0, 0x03, 0x00, 0x01, 0x14}}, // светодиод
    {0, 0, 6, {0x06, 0x20, 0, 0x02, 0x01, 0x00}},       // проверка подлинности окончена
};

// Пакет кнопки Xbox (0x07) с флагом "ждёт подтверждения" (0x30): без
// подтверждения One S шлёт его снова и снова. Номер - из пакета.
constexpr uint8_t kGipVirtualKey = 0x07;
constexpr uint8_t kGipAckWanted  = 0x30;
constexpr uint8_t kGuideAck[]    = {0x01, 0x20, 0, 0x09, 0x00, 0x07, 0x20, 0x02, 0, 0, 0, 0, 0};
static_assert(sizeof(kGuideAck) <= kOutBytes, "the ack fits the out buffer");

Pad* find(uint8_t addr) {
    for (Pad& p : s_pad) {
        if (p.addr == addr) return &p;
    }
    return nullptr;
}

uint8_t slot(const Pad& p) {
    return static_cast<uint8_t>(&p - s_pad);
}

bool xfer(uint8_t addr, uint8_t ep, uint8_t* buf, uint16_t len) {
    if (!usbh_edpt_claim(addr, ep)) return false;
    if (usbh_edpt_xfer(addr, ep, buf, len)) return true;
    usbh_edpt_release(addr, ep);
    return false;
}

bool arm_in(Pad& p) {
    return xfer(p.addr, p.ep_in, s_in[slot(p)], kInBytes);
}

bool send(Pad& p, const uint8_t* data, uint8_t len, uint8_t seq) {
    uint8_t* out = s_out[slot(p)];
    std::memcpy(out, data, len);
    out[2] = seq;
    return xfer(p.addr, p.ep_out, out, len);
}

// Следующий пакет запуска этой модели. Следующий за ним уходит из
// обработчика завершения, пакеты не наслаиваются.
void send_next_init(Pad& p) {
    uint16_t vid = 0;
    uint16_t pid = 0;
    tuh_vid_pid_get(p.addr, &vid, &pid);
    while (p.init < std::size(kGipInit)) {
        const GipInit& g = kGipInit[p.init++];
        if (g.vid != 0 && (g.vid != vid || g.pid != pid)) continue;
        if (!send(p, g.data, g.len, p.seq++)) debug_logf("usb: Xbox pad %u: init packet %u not sent\n", p.addr, p.init - 1u);
        return;
    }
}

void log_first(const Pad& p, const uint8_t* in, uint16_t len) {
    static const char kHex[] = "0123456789ABCDEF";
    char hex[3 * 20 + 1];
    const uint16_t n = len < 20u ? len : 20u;
    for (uint16_t i = 0; i < n; ++i) {
        hex[i * 3u]      = kHex[in[i] >> 4];
        hex[i * 3u + 1u] = kHex[in[i] & 0x0fu];
        hex[i * 3u + 2u] = ' ';
    }
    hex[n * 3u] = '\0';
    debug_logf("usb: first report Xbox pad %u, %u B: %s\n", p.addr, len, hex);
}

void packet(Pad& p, const uint8_t* in, uint16_t len) {
    if (p.proto == XboxProto::One && len >= 3 && in[0] == kGipVirtualKey && in[1] == kGipAckWanted) send(p, kGuideAck, sizeof(kGuideAck), in[2]);
    uint8_t report[devices::hid::kPadReportBytes];
    if (!devices::hid::xbox_to_pad(p.proto, in, len, report)) return;
    if (!p.logged) {
        p.logged = true;
        log_first(p, in, len);
    }
    xbox_pad_report(p.slot, report, sizeof(report));
}

} // namespace

bool xbox_init() {
    for (Pad& p : s_pad) {
        p = Pad{};
    }
    return true;
}

// Стек снимается целиком (тёплый перезапуск хоста): роль геймпада
// отпускается, иначе счёт геймпадов разойдётся с подключёнными.
bool xbox_deinit() {
    for (Pad& p : s_pad) {
        if (p.taken) xbox_pad_drop(p.slot);
        p = Pad{};
    }
    return true;
}

uint16_t xbox_open(uint8_t rhport, uint8_t addr, const tusb_desc_interface_t* itf, uint16_t max_len) {
    (void)rhport;
    if (itf->bInterfaceClass != TUSB_CLASS_VENDOR_SPECIFIC || itf->bAlternateSetting != 0 || itf->bNumEndpoints != 2) return 0;
    XboxProto proto = XboxProto::X360;
    if (itf->bInterfaceSubClass == kSubOne && itf->bInterfaceProtocol == kProtoOne && itf->bInterfaceNumber == 0) {
        proto = XboxProto::One;
    } else if (itf->bInterfaceSubClass != kSub360 || itf->bInterfaceProtocol != kProto360) {
        return 0;
    }
    Pad* p = find(0);
    if (p == nullptr) {
        debug_logf("usb: Xbox pad on device %u not taken: %u pads already\n", addr, kMaxPads);
        return 0;
    }
    // Интерфейс со всем, что за ним до следующего: у 360 между ним и
    // точками лежит свой дескриптор.
    const uint8_t* const begin = reinterpret_cast<const uint8_t*>(itf);
    const uint8_t* const end   = begin + max_len;
    const uint8_t* d           = tu_desc_next(begin);
    uint8_t ep_in              = 0;
    uint8_t ep_out             = 0;
    while (tu_desc_in_bounds(d, end) && tu_desc_len(d) != 0 && tu_desc_type(d) != TUSB_DESC_INTERFACE) {
        const auto* ep = reinterpret_cast<const tusb_desc_endpoint_t*>(d);
        if (tu_desc_type(d) == TUSB_DESC_ENDPOINT && ep->bmAttributes.xfer == TUSB_XFER_INTERRUPT && tuh_edpt_open(addr, ep)) {
            (tu_edpt_dir(ep->bEndpointAddress) == TUSB_DIR_IN ? ep_in : ep_out) = ep->bEndpointAddress;
        }
        d = tu_desc_next(d);
    }
    if (ep_in == 0 || ep_out == 0) return 0;
    *p        = Pad{};
    p->addr   = addr;
    p->itf    = itf->bInterfaceNumber;
    p->ep_in  = ep_in;
    p->ep_out = ep_out;
    p->proto  = proto;
    return static_cast<uint16_t>(d - begin);
}

bool xbox_set_config(uint8_t addr, uint8_t itf_num) {
    usbh_driver_set_config_complete(addr, itf_num);
    Pad* p = find(addr);
    if (p == nullptr || p->itf != itf_num) return true;
    debug_logf("usb: Xbox %s gamepad on device %u\n", p->proto == XboxProto::One ? "One" : "360", addr);
    p->taken = xbox_pad_take(addr, p->slot);
    if (!p->taken) return true;
    if (!arm_in(*p)) debug_logf("usb: report from Xbox pad %u not armed\n", addr);
    if (p->proto == XboxProto::One) send_next_init(*p);
    return true;
}

bool xbox_xfer_cb(uint8_t addr, uint8_t ep, xfer_result_t result, uint32_t bytes) {
    Pad* p = find(addr);
    if (p == nullptr || !p->taken) return false;
    if (ep == p->ep_out) {
        if (p->proto == XboxProto::One) send_next_init(*p);
        return true;
    }
    if (result == XFER_RESULT_SUCCESS) packet(*p, s_in[slot(*p)], static_cast<uint16_t>(bytes));
    // Не прошёл - подберёт сторож.
    arm_in(*p);
    return true;
}

void xbox_close(uint8_t addr) {
    Pad* p = find(addr);
    if (p == nullptr || addr == 0) return;
    if (p->taken) xbox_pad_drop(p->slot);
    debug_logf("usb: Xbox pad on device %u detached\n", addr);
    *p = Pad{};
}

namespace {
// Сторож: заказать отчёт там, где заказ не прошёл.
void xbox_tick(uint32_t) {
    for (Pad& p : s_pad) {
        if (!p.taken || usbh_edpt_busy(p.addr, p.ep_in)) continue;
        if (arm_in(p)) ++g_rearms;
    }
}

uint8_t xbox_roles(uint8_t addr) {
    const Pad* p = addr != 0 ? find(addr) : nullptr;
    return p != nullptr && p->taken ? platform::kUsbRoleGamepad : 0;
}
} // namespace

const UsbModule kXboxModule = {"Xbox", nullptr, xbox_tick, xbox_roles, nullptr, nullptr, nullptr};

} // namespace rp2350::usb
