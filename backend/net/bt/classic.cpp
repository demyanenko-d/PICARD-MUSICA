// SPDX-License-Identifier: MIT
// Classic: ответы на вопросы сопряжения, каналы L2CAP, описание устройства по
// SDP, отчёты HID.

#include <cinttypes>
#include <cstring>

#include "platform/log.h"

#include "net/bt/host.h"
#include "net/bt/host_defs.h"

namespace net::bt {
namespace {

constexpr uint8_t kEvPin          = 0x16;
constexpr uint8_t kEvKeyRequest   = 0x17;
constexpr uint8_t kEvNewKey       = 0x18;
constexpr uint8_t kEvIoCapability = 0x31;
constexpr uint8_t kEvConfirm      = 0x33;
constexpr uint8_t kEvPasskeyAsk   = 0x34;
constexpr uint8_t kEvPasskeyShow  = 0x3b;

constexpr uint16_t kPinNone          = 0x040e;
constexpr uint16_t kIoCapabilityNone = 0x0434;
constexpr uint8_t kPairingNotAllowed = 0x18;

// Команды канала управления L2CAP.
constexpr uint8_t kReject         = 0x01;
constexpr uint8_t kConnectAsk     = 0x02;
constexpr uint8_t kConnectAnswer  = 0x03;
constexpr uint8_t kConfigAsk      = 0x04;
constexpr uint8_t kConfigAnswer   = 0x05;
constexpr uint8_t kCloseAsk       = 0x06;
constexpr uint8_t kCloseAnswer    = 0x07;
constexpr uint8_t kEchoAsk        = 0x08;
constexpr uint8_t kEchoAnswer     = 0x09;
constexpr uint8_t kFeaturesAsk    = 0x0a;
constexpr uint8_t kFeaturesAnswer = 0x0b;

constexpr uint8_t kAsked     = 1;
constexpr uint8_t kUp        = 2;  // номер канала у устройства известен
constexpr uint8_t kOursOk    = 4;  // наши настройки приняты
constexpr uint8_t kTheirsOk  = 8;  // настройки устройства приняты
constexpr uint8_t kPlain     = 16; // настройки посланы без MTU
constexpr uint8_t kBothSides = kOursOk | kTheirsOk;

constexpr uint16_t kPsm[] = {0x0001, 0x0011, 0x0013}; // SDP, управление HID, прерывания HID

constexpr uint8_t kSdpAsk      = 0x06;
constexpr uint8_t kSdpAnswer   = 0x07;
constexpr uint16_t kClassHid   = 0x1124;
constexpr uint16_t kClassId    = 0x1200; // сведения об изготовителе
constexpr uint16_t kAttrVid    = 0x0201;
constexpr uint16_t kAttrPid    = 0x0202;
constexpr uint16_t kAttrDesc   = 0x0206;
constexpr uint32_t kSdpPortion = 224; // ответ вместе с заголовком влезает в кадр

constexpr uint8_t kHidInput  = 0xa1;
constexpr uint8_t kHidOutput = 0xa2;
constexpr uint8_t kHidUnplug = 0x15;

// Элемент данных SDP: вид в старших пяти разрядах заголовка, длина - в трёх.
struct Element {
    uint8_t type;
    const uint8_t* p;
    uint32_t n;
};
constexpr uint8_t kNumber = 1, kText = 4, kList = 6;

bool element(const uint8_t*& p, const uint8_t* end, Element& e) {
    if (p >= end) return false;
    const uint8_t size = *p & 7u;
    e.type             = *p++ >> 3;
    if (size < 5u) {
        e.n = e.type == 0 ? 0 : 1u << size;
    } else {
        const uint32_t bytes = 1u << (size - 5u);
        if (static_cast<uint32_t>(end - p) < bytes) return false;
        e.n = 0;
        for (uint32_t i = 0; i < bytes; ++i) {
            e.n = e.n << 8 | *p++;
        }
    }
    e.p = p;
    if (static_cast<uint32_t>(end - p) < e.n) return false;
    p += e.n;
    return true;
}

// Значение признака id в ответе: список служб, в службе пары "номер, значение".
bool attribute(const uint8_t* p, uint32_t n, uint16_t id, Element& value) {
    Element all;
    const uint8_t* const end = p + n;
    if (!element(p, end, all) || all.type != kList) return false;
    const uint8_t* s = all.p;
    for (Element service; element(s, all.p + all.n, service);) {
        const uint8_t* a                 = service.p;
        const uint8_t* const service_end = service.p + service.n;
        for (Element name; element(a, service_end, name) && element(a, service_end, value);) {
            if (name.type == kNumber && name.n == 2 && get16be(name.p) == id) return true;
        }
    }
    return false;
}

uint16_t number(const uint8_t* p, uint32_t n, uint16_t id) {
    Element e;
    return attribute(p, n, id, e) && e.type == kNumber && e.n == 2 ? get16be(e.p) : uint16_t{0};
}

// Дескриптор отчётов: список списков "вид 0x22, строка".
bool report_descriptor(const uint8_t* p, uint32_t n, Element& desc) {
    Element all;
    if (!attribute(p, n, kAttrDesc, all) || all.type != kList) return false;
    const uint8_t* s = all.p;
    for (Element one; element(s, all.p + all.n, one);) {
        const uint8_t* d         = one.p;
        const uint8_t* const end = one.p + one.n;
        Element type;
        if (one.type == kList && element(d, end, type) && element(d, end, desc) && type.n == 1 && *type.p == 0x22 && desc.type == kText) return true;
    }
    return false;
}

} // namespace

// --- Сопряжение ---

void Host::classic_pairing(uint8_t code, const uint8_t* p, uint32_t n) {
    if (n < 6u) return;
    const uint8_t* const addr = p;
    const Link* const l       = by_addr(addr, false);
    const bool pairing        = l != nullptr && is_attempt(*l) && attempt_pairs_;
    uint8_t d[23]             = {};
    std::memcpy(d, addr, 6);
    switch (code) {
        case kEvKeyRequest: {
            const Bond* const b = pairing ? &fresh_ : bond_for(addr, false);
            if (b == nullptr || b->flags == 0) {
                command(kLinkKeyNone, d, 6);
                break;
            }
            std::memcpy(d + 6, b->key, 16);
            command(kLinkKeyReply, d, 22);
            break;
        }
        case kEvNewKey: {
            if (n < 23u) break;
            Bond* const b = pairing ? &fresh_ : bond_for(addr, false);
            if (b == nullptr) break;
            b->flags |= kBondUsed;
            std::memcpy(b->key, p + 6, 16);
            b->key_type = p[22];
            debug_logf("bt: new link key, type %u\n", p[22]);
            break;
        }
        case kEvPin: {
            // Старое сопряжение: код набирают на клавиатуре, у мыши он 0000.
            if (!pairing) {
                command(kPinNone, d, 6);
                break;
            }
            uint32_t pin = 0;
            if (target_.kind != DeviceKind::Mouse && target_.kind != DeviceKind::Gamepad) {
                uint8_t r[2];
                port_.random(port_.self, r, sizeof(r));
                pin      = 1000u + get16(r) % 9000u;
                attempt_ = Attempt{Phase::Passkey, Fault::None, 4, pin};
            }
            d[6] = 4;
            for (uint32_t i = 4; i-- != 0; pin /= 10u) {
                d[7 + i] = static_cast<uint8_t>('0' + pin % 10u);
            }
            command(kPinReply, d, 23);
            break;
        }
        case kEvIoCapability:
            if (pairing) {
                // Экран без клавиатуры; без требования защиты, с сохранением ключа.
                d[8] = 4;
                command(kIoCapabilityReply, d, 9);
            } else {
                d[6] = kPairingNotAllowed;
                command(kIoCapabilityNone, d, 7);
            }
            break;
        case kEvConfirm:
            if (pairing) command(kConfirmReply, d, 6);
            break;
        case kEvPasskeyAsk:
            command(kPasskeyNone, d, 6);
            break;
        case kEvPasskeyShow:
            if (pairing && n >= 10u) attempt_ = Attempt{Phase::Passkey, Fault::None, 6, get32(p + 6)};
            break;
        default:
            break;
    }
}

// --- Каналы L2CAP ---

void Host::signal(Link& l, uint8_t code, uint8_t id, const uint8_t* p, uint32_t n) {
    uint8_t d[4 + 16] = {code, id};
    put16(d + 2, n);
    std::memcpy(d + 4, p, n);
    send(l, l.le ? kCidLeSignal : kCidSignal, d, 4u + n);
}

// В кадре может быть несколько команд.
void Host::classic_signal(Link& l, const uint8_t* p, uint32_t n) {
    while (n >= 4u) {
        const uint32_t len = get16(p + 2);
        if (len > n - 4u) return;
        classic_command(l, p[0], p[1], p + 4, len);
        if (l.stage == Stage::Closing) return;
        p += 4u + len;
        n -= 4u + len;
    }
}

void Host::channel_open(Link& l, Service s) {
    uint8_t d[4];
    put16(d, kPsm[s]);
    put16(d + 2, kFirstCid + s);
    l.channel[s] = Channel{0, kAsked};
    if (++signal_id_ == 0) signal_id_ = 1;
    signal(l, kConnectAsk, signal_id_, d, sizeof(d));
}

void Host::channel_configure(Link& l, Channel& c) {
    uint8_t d[8] = {0, 0, 0, 0, 1, 2}; // канал, признаки, настройка 1 - MTU
    put16(d, c.remote);
    put16(d + 6, kMtu);
    if (++signal_id_ == 0) signal_id_ = 1;
    signal(l, kConfigAsk, signal_id_, d, (c.flags & kPlain) != 0 ? 4 : sizeof(d));
}

void Host::channel_ready(Link& l, Channel& c) {
    if ((c.flags & kBothSides) != kBothSides || &c != &l.channel[Sdp] || disc_.link != index(l) || disc_.ask != Ask::None) return;
    disc_.ask = Ask::SdpId;
    sdp_ask(l, nullptr, 0);
}

void Host::classic_command(Link& l, uint8_t code, uint8_t id, const uint8_t* p, uint32_t n) {
    // Канал по нашему номеру; nullptr - такого нет.
    const auto channel = [&l](uint16_t cid) -> Channel* {
        const uint32_t i = static_cast<uint32_t>(cid) - kFirstCid;
        return i < kChannels && l.channel[i].flags != 0 ? &l.channel[i] : nullptr;
    };
    switch (code) {
        case kConnectAsk: {
            if (n < 4u) break;
            uint8_t d[8] = {};
            put16(d + 2, get16(p + 2));
            d[4]               = 2; // такой службы нет
            uint32_t s         = kChannels;
            const uint16_t psm = get16(p);
            if (psm == kPsm[Control]) s = Control;
            if (psm == kPsm[Interrupt]) s = Interrupt;
            // Встречный вызов: канал уже открываем мы.
            if (s != kChannels && (l.channel[s].flags & kUp) == 0) {
                l.channel[s] = Channel{get16(p + 2), kUp};
                put16(d, kFirstCid + s);
                d[4] = 0;
            }
            signal(l, kConnectAnswer, id, d, sizeof(d));
            if (d[4] == 0) channel_configure(l, l.channel[s]);
            break;
        }
        case kConnectAnswer: {
            if (n < 8u) break;
            const uint16_t result = get16(p + 4);
            Channel* const c      = channel(get16(p + 2));
            if (c == nullptr || (c->flags & kUp) != 0 || result == 1u) break; // 1 - ещё решает
            if (result != 0) {
                debug_logf("bt: link %" PRIu32 " channel %04X refused, result %u\n", index(l), get16(p + 2), result);
                fail(l, Fault::NoHid);
                break;
            }
            c->remote = get16(p);
            c->flags  = kUp;
            channel_configure(l, *c);
            break;
        }
        case kConfigAsk: {
            Channel* const c = n >= 4u ? channel(get16(p)) : nullptr;
            if (c == nullptr) break;
            const bool more = (get16(p + 2) & 1u) != 0;
            uint8_t d[6]    = {};
            put16(d, c->remote);
            d[2] = more ? 1 : 0;
            signal(l, kConfigAnswer, id, d, sizeof(d));
            if (more) break;
            c->flags |= kTheirsOk;
            channel_ready(l, *c);
            break;
        }
        case kConfigAnswer: {
            Channel* const c = n >= 6u ? channel(get16(p)) : nullptr;
            if (c == nullptr || get16(p + 4) == 4u) break; // 4 - ещё решает
            if (get16(p + 4) == 0) {
                c->flags |= kOursOk;
                channel_ready(l, *c);
            } else if ((c->flags & kPlain) == 0) {
                c->flags |= kPlain;
                channel_configure(l, *c);
            } else {
                fail(l, Fault::NoHid);
            }
            break;
        }
        case kCloseAsk: {
            if (n < 4u) break;
            signal(l, kCloseAnswer, id, p, 4);
            Channel* const c = channel(get16(p));
            if (c == nullptr) break;
            const bool hid = c != &l.channel[Sdp];
            *c             = Channel{};
            if (hid && l.stage == Stage::Ready) {
                debug_logf("bt: link %" PRIu32 " closed by the device\n", index(l));
                close(l);
            }
            break;
        }
        case kEchoAsk:
            signal(l, kEchoAnswer, id, nullptr, 0);
            break;
        case kFeaturesAsk: {
            if (n < 2u) break;
            // 2 - возможности (нет никаких), 3 - постоянные каналы (только управление).
            uint8_t d[12]       = {p[0], p[1]};
            const uint16_t type = get16(p);
            d[2]                = type == 2u || type == 3u ? 0 : 1;
            if (type == 3u) d[4] = 2;
            signal(l, kFeaturesAnswer, id, d, type == 2u ? 8 : type == 3u ? 12 : 4);
            break;
        }
        case kReject:
        case kCloseAnswer:
        case kEchoAnswer:
        case kFeaturesAnswer:
            break;
        default: {
            const uint8_t d[2] = {};
            signal(l, kReject, id, d, sizeof(d));
            break;
        }
    }
}

bool Host::classic_open(const Link& l) {
    return (l.channel[Control].flags & l.channel[Interrupt].flags & kBothSides) == kBothSides;
}

void Host::classic_channels(Link& l) {
    if (classic_open(l)) {
        finish(l);
        return;
    }
    // Вызвавшее нас устройство открывает каналы само; не открыло - мы.
    if (!l.ours && now_us_ - l.since_us < 3000000u) return;
    if (l.channel[Control].flags == 0) channel_open(l, Control);
    if ((l.channel[Control].flags & kBothSides) == kBothSides && l.channel[Interrupt].flags == 0) channel_open(l, Interrupt);
}

bool Host::hid_send(uint32_t link, const uint8_t* p, uint32_t n) {
    uint8_t d[kSendBytes];
    if (!hid_ready(link) || n >= sizeof(d)) return false;
    Link& l = link_[link];
    d[0]    = kHidOutput;
    std::memcpy(d + 1, p, n);
    send(l, l.channel[Interrupt].remote, d, n + 1u);
    return true;
}

void Host::classic_frame(Link& l, Service s, const uint8_t* p, uint32_t n) {
    if (s == Sdp) {
        if (disc_.link == index(l)) sdp_answer(l, p, n);
        return;
    }
    if (n >= 1u && s == Control && p[0] == kHidUnplug) {
        debug_logf("bt: link %" PRIu32 " unplugged by the device\n", index(l));
        close(l);
        return;
    }
    // Без шифра отчётам не верим: адрес легко подделать.
    if (s == Interrupt && n >= 2u && p[0] == kHidInput && l.open && (l.encrypted || l.plain)) port_.hid_report(port_.self, index(l), p + 1, n - 1u);
}

// --- Описание устройства ---

void Host::classic_describe(Link& l) {
    disc_.ask = Ask::None;
    channel_open(l, Sdp);
}

// Служба по классу и её признаки одним запросом; more - место, на котором
// прервался прошлый ответ.
void Host::sdp_ask(Link& l, const uint8_t* more, uint32_t n) {
    const bool id = disc_.ask == Ask::SdpId;
    uint8_t d[kSendBytes];
    uint32_t at = 0;
    d[at++]     = kSdpAsk;
    put16be(d + at, 1);
    at      += 4; // номер запроса и длина
    d[at++]  = 0x35;
    d[at++]  = 3;
    d[at++]  = 0x19;
    put16be(d + at, id ? kClassId : kClassHid);
    at += 2;
    put16be(d + at, kSdpPortion);
    at      += 2;
    d[at++]  = 0x35;
    d[at++]  = id ? 6 : 3;
    d[at++]  = 0x09;
    put16be(d + at, id ? kAttrVid : kAttrDesc);
    at += 2;
    if (id) {
        d[at++] = 0x09;
        put16be(d + at, kAttrPid);
        at += 2;
    }
    d[at++] = static_cast<uint8_t>(n);
    if (n != 0) std::memcpy(d + at, more, n);
    at += n;
    put16be(d + 3, at - 5u);
    send(l, l.channel[Sdp].remote, d, at);
}

void Host::sdp_answer(Link& l, const uint8_t* p, uint32_t n) {
    constexpr uint32_t kMoreMax = 16;
    const uint32_t count        = n >= 8u && p[0] == kSdpAnswer ? get16be(p + 5) : 0;
    if (count != 0 && 8u + count <= n) {
        const uint8_t* const more = p + 7 + count;
        if (disc_.bytes + count > sizeof(disc_.data)) {
            debug_logf("bt: link %" PRIu32 " description is longer than %u B\n", index(l), static_cast<unsigned>(sizeof(disc_.data)));
            fail(l, Fault::NoHid);
            return;
        }
        std::memcpy(disc_.data + disc_.bytes, p + 7, count);
        disc_.bytes += count;
        if (more[0] != 0 && more[0] <= kMoreMax && 8u + count + more[0] <= n) {
            sdp_ask(l, more + 1, more[0]);
            return;
        }
    }
    if (disc_.ask == Ask::SdpId) {
        l.vid       = number(disc_.data, disc_.bytes, kAttrVid);
        l.pid       = number(disc_.data, disc_.bytes, kAttrPid);
        disc_.ask   = Ask::SdpHid;
        disc_.bytes = 0;
        sdp_ask(l, nullptr, 0);
        return;
    }
    Element desc{};
    if (!report_descriptor(disc_.data, disc_.bytes, desc)) {
        desc.n = 0;
        debug_logf("bt: link %" PRIu32 " description without reports, %" PRIu32 " B, last answer %02X, %" PRIu32 " B\n", index(l), disc_.bytes,
                   n != 0 ? p[0] : 0, n);
    }
    described(l, desc.p, desc.n);
    if (l.stage == Stage::Closing) return;
    uint8_t d[4];
    put16(d, l.channel[Sdp].remote);
    put16(d + 2, kFirstCid + Sdp);
    if (++signal_id_ == 0) signal_id_ = 1;
    signal(l, kCloseAsk, signal_id_, d, sizeof(d));
    l.channel[Sdp] = Channel{};
    disc_.link     = kNobody;
    stage(l, Stage::Channels);
}

} // namespace net::bt
