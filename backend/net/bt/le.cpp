// SPDX-License-Identifier: MIT
// LE: сопряжение (SMP, прежний способ), описание устройства по GATT, отчёты
// уведомлениями.

#include <cinttypes>
#include <cstring>

#include "platform/log.h"

#include "net/bt/crypto.h"
#include "net/bt/host.h"
#include "net/bt/host_defs.h"

namespace net::bt {
namespace {

constexpr uint8_t kSmpAsk     = 0x01;
constexpr uint8_t kSmpAnswer  = 0x02;
constexpr uint8_t kSmpConfirm = 0x03;
constexpr uint8_t kSmpRandom  = 0x04;
constexpr uint8_t kSmpFailed  = 0x05;
constexpr uint8_t kSmpKey     = 0x06;
constexpr uint8_t kSmpKeyId   = 0x07;

constexpr uint8_t kNeedProtection = 4; // разряд требований: код обязателен
constexpr uint8_t kSendsKey       = 1; // разряд раздачи: ключ на будущее

constexpr uint8_t kAttError     = 0x01;
constexpr uint8_t kAttMtuAsk    = 0x02;
constexpr uint8_t kAttMtu       = 0x03;
constexpr uint8_t kAttListAsk   = 0x04;
constexpr uint8_t kAttList      = 0x05;
constexpr uint8_t kAttFindAsk   = 0x06;
constexpr uint8_t kAttFind      = 0x07;
constexpr uint8_t kAttByTypeAsk = 0x08;
constexpr uint8_t kAttByType    = 0x09;
constexpr uint8_t kAttReadAsk   = 0x0a;
constexpr uint8_t kAttRead      = 0x0b;
constexpr uint8_t kAttMoreAsk   = 0x0c;
constexpr uint8_t kAttMore      = 0x0d;
constexpr uint8_t kAttWriteAsk  = 0x12;
constexpr uint8_t kAttWritten   = 0x13;
constexpr uint8_t kAttNotify    = 0x1b;
constexpr uint8_t kAttIndicate  = 0x1d;
constexpr uint8_t kAttConfirm   = 0x1e;
constexpr uint8_t kNotSupported = 0x06;

constexpr uint16_t kUuidService        = 0x2800;
constexpr uint16_t kUuidCharacteristic = 0x2803;
constexpr uint16_t kUuidCccd           = 0x2902;
constexpr uint16_t kUuidReportRef      = 0x2908;
constexpr uint16_t kUuidHid            = 0x1812;
constexpr uint16_t kUuidId             = 0x2a50;
constexpr uint16_t kUuidMap            = 0x2a4b;
constexpr uint16_t kUuidReport         = 0x2a4d;
constexpr uint8_t kReportInput         = 1;

constexpr uint16_t kLeMtu     = 247;
constexpr uint16_t kLeMtuBase = 23;

constexpr uint8_t kParamsAsk    = 0x12;
constexpr uint8_t kParamsAnswer = 0x13;

} // namespace

// --- Сопряжение ---

void Host::le_encrypt(Link& l, const uint8_t* key, const uint8_t* rand, const uint8_t* ediv) {
    uint8_t d[28] = {};
    put16(d, l.handle);
    if (rand != nullptr) std::memcpy(d + 2, rand, 8);
    if (ediv != nullptr) std::memcpy(d + 10, ediv, 2);
    std::memcpy(d + 12, key, 16);
    command(kLeEncrypt, d, sizeof(d));
}

// Экран без клавиатуры, код - если его потребует устройство; ключ раздаёт оно.
void Host::le_pair(Link& l) {
    smp_                             = Smp{};
    static constexpr uint8_t kAsk[7] = {kSmpAsk, 0, 0, 1, 16, 0, kSendsKey};
    std::memcpy(smp_.request, kAsk, sizeof(kAsk));
    send(l, kCidSmp, kAsk, sizeof(kAsk));
}

void Host::le_smp(Link& l, const uint8_t* p, uint32_t n) {
    if (n == 0 || !is_attempt(l) || !attempt_pairs_) return;
    PairingAddresses a{};
    std::memcpy(a.initiator, hci_.info().addr, 6);
    std::memcpy(a.responder, l.addr, 6);
    a.responder_type   = l.addr_type;
    uint8_t out[17]    = {};
    uint8_t(&body)[16] = *reinterpret_cast<uint8_t(*)[16]>(out + 1);
    if (p[0] == kSmpAnswer && n >= 7u && l.stage == Stage::Secure) {
        std::memcpy(smp_.response, p, 7);
        // Код набирает клавиатура: у неё есть клавиши (2 или 4), и она требует
        // защиты. Иначе ключ сопряжения - нули.
        if ((p[3] & kNeedProtection) != 0 && (p[1] == 2u || p[1] == 4u)) {
            uint8_t r[4];
            port_.random(port_.self, r, sizeof(r));
            const uint32_t code = get32(r) % 1000000u;
            put16(smp_.tk, code);
            put16(smp_.tk + 2, code >> 16);
            attempt_ = Attempt{Phase::Passkey, Fault::None, 6, code};
        }
        port_.random(port_.self, smp_.random, sizeof(smp_.random));
        pairing_confirm(smp_.tk, smp_.random, smp_.request, smp_.response, a, body);
        out[0] = kSmpConfirm;
        send(l, kCidSmp, out, sizeof(out));
    } else if (p[0] == kSmpConfirm && n >= 17u) {
        std::memcpy(smp_.confirm, p + 1, 16);
        out[0] = kSmpRandom;
        std::memcpy(body, smp_.random, 16);
        send(l, kCidSmp, out, sizeof(out));
    } else if (p[0] == kSmpRandom && n >= 17u && l.stage == Stage::Secure) {
        uint8_t theirs[16];
        std::memcpy(theirs, p + 1, 16);
        pairing_confirm(smp_.tk, theirs, smp_.request, smp_.response, a, body);
        if (std::memcmp(body, smp_.confirm, 16) != 0) {
            out[0] = kSmpFailed;
            out[1] = 4; // проверка не сошлась
            send(l, kCidSmp, out, 2);
            fail(l, Fault::Pairing);
            return;
        }
        pairing_key(smp_.tk, theirs, smp_.random, body);
        // Ключ короче 16 байт: старшие - нули.
        for (uint32_t i = smp_.response[4]; i < 16u; ++i) {
            body[i] = 0;
        }
        le_encrypt(l, body, nullptr, nullptr);
    } else if (p[0] == kSmpFailed) {
        debug_logf("bt: link %" PRIu32 " pairing refused by the device, reason %u\n", index(l), n >= 2u ? p[1] : 0u);
        fail(l, Fault::Pairing);
    } else if (p[0] == kSmpKey && n >= 17u) {
        std::memcpy(fresh_.key, p + 1, 16);
    } else if (p[0] == kSmpKeyId && n >= 11u) {
        // Ключ может опередить событие о шифре: они идут разными точками USB.
        fresh_.flags = kBondUsed;
        std::memcpy(fresh_.ediv, p + 1, 2);
        std::memcpy(fresh_.rand, p + 3, 8);
        // Старшие разряды случайного адреса 01: он меняется, и по нему
        // устройство второй раз не узнать.
        if (l.addr_type != 0 && l.addr[5] >> 6 == 1u) debug_logf("bt: link %" PRIu32 " uses a changing address, will not reconnect by itself\n", index(l));
        if (l.stage == Stage::Keys) stage(l, Stage::Wait);
    }
}

// Устройство просит свой интервал опроса - разрешаем. Поток таких просьб
// вытеснил бы из очереди команду разрыва: при занятой очереди - отказ.
void Host::le_signal(Link& l, const uint8_t* p, uint32_t n) {
    if (n < 12u || p[0] != kParamsAsk) return;
    const bool take         = hci_.queue_empty();
    const uint8_t answer[2] = {static_cast<uint8_t>(take ? 0 : 1)};
    signal(l, kParamsAnswer, p[1], answer, sizeof(answer));
    if (!take) return;
    uint8_t d[14] = {};
    put16(d, l.handle);
    std::memcpy(d + 2, p + 4, 8); // интервалы, пропуск, срок обрыва
    command(kLeUpdate, d, sizeof(d));
}

// --- Описание по GATT ---

void Host::le_describe(Link& l) {
    disc_.mtu   = kLeMtuBase;
    disc_.first = disc_.last = disc_.map = 0;
    l.reports                            = 0;
    le_ask(l, Ask::Mtu);
}

void Host::le_ask(Link& l, Ask a) {
    disc_.ask       = a;
    uint8_t d[9]    = {};
    uint32_t n      = 0;
    const Report& r = l.report[disc_.report < kReports ? disc_.report : 0];
    switch (a) {
        case Ask::Mtu:
            d[0] = kAttMtuAsk;
            put16(d + 1, kLeMtu);
            n = 3;
            break;
        case Ask::Services:
            d[0] = kAttFindAsk;
            put16(d + 1, 1);
            put16(d + 3, 0xffff);
            put16(d + 5, kUuidService);
            put16(d + 7, kUuidHid);
            n = 9;
            break;
        case Ask::Attributes:
            d[0] = kAttListAsk;
            put16(d + 1, disc_.first);
            put16(d + 3, disc_.last);
            n = 5;
            break;
        case Ask::Refs:
            d[0] = kAttReadAsk;
            put16(d + 1, r.ref);
            n = 3;
            break;
        case Ask::Id:
            d[0] = kAttByTypeAsk;
            put16(d + 1, 1);
            put16(d + 3, 0xffff);
            put16(d + 5, kUuidId);
            n = 7;
            break;
        case Ask::Map:
            d[0] = disc_.bytes == 0 ? kAttReadAsk : kAttMoreAsk;
            put16(d + 1, disc_.map);
            put16(d + 3, disc_.bytes);
            n = disc_.bytes == 0 ? 3 : 5;
            break;
        case Ask::Notify:
            d[0] = kAttWriteAsk;
            put16(d + 1, r.cccd);
            d[3] = 1;
            n    = 5;
            break;
        default:
            return;
    }
    send(l, kCidAtt, d, n);
}

// Список "номер, вид": значение характеристики стоит под её собственным видом,
// за ним её описания.
void Host::le_attributes(Link& l, const uint8_t* p, uint32_t n) {
    const uint32_t row = p[0] == 1u ? 4 : 18; // виды по 16 и по 128 разрядов
    uint16_t last      = disc_.last;
    for (uint32_t at = 1; at + row <= n; at += row) {
        last                = get16(p + at);
        const uint16_t type = row == 4u ? get16(p + at + 2) : uint16_t{0};
        Report* const r     = disc_.report < l.reports ? &l.report[disc_.report] : nullptr;
        if (type == kUuidCharacteristic) {
            disc_.report = kNobody;
        } else if (type == kUuidReport && l.reports < kReports) {
            disc_.report          = l.reports;
            l.report[l.reports++] = Report{last, 0, 0, 0};
        } else if (type == kUuidMap && disc_.map == 0) {
            disc_.map = last;
        } else if (type == kUuidCccd && r != nullptr) {
            r->cccd = last;
        } else if (type == kUuidReportRef && r != nullptr) {
            r->ref = last;
        }
    }
    if (last < disc_.last) {
        disc_.first = static_cast<uint16_t>(last + 1u);
        le_ask(l, Ask::Attributes);
        return;
    }
    disc_.report = kNobody;
    le_next_report(l, false);
}

// Следующий отчёт: прочитать его номер или включить уведомления.
void Host::le_next_report(Link& l, bool notify) {
    while (++disc_.report < l.reports) { // с kNobody - к нулевому
        const Report& r = l.report[disc_.report];
        if (notify ? r.value != 0 && r.cccd != 0 : r.ref != 0) {
            le_ask(l, notify ? Ask::Notify : Ask::Refs);
            return;
        }
    }
    if (notify) {
        disc_.link = kNobody;
        finish(l);
    } else {
        le_ask(l, Ask::Id);
    }
}

void Host::le_att(Link& l, const uint8_t* p, uint32_t n) {
    if (n == 0) return;
    const uint8_t code = p[0];
    if (code == kAttNotify || code == kAttIndicate) {
        if (code == kAttIndicate) send(l, kCidAtt, &kAttConfirm, 1);
        if (n < 4u || !l.open || !l.encrypted) return;
        const uint16_t value = get16(p + 1);
        for (uint32_t i = 0; i < l.reports; ++i) {
            if (l.report[i].value != value) continue;
            // Номер отчёта в уведомлении не идёт: ставится на место номера
            // атрибута.
            uint8_t* const start = l.rx + kFrameBytes + 2;
            if (l.report[i].id != 0) start[0] = l.report[i].id;
            port_.hid_report(port_.self, index(l), l.report[i].id != 0 ? start : start + 1, l.report[i].id != 0 ? n - 2u : n - 3u);
            return;
        }
        return;
    }
    // Вопросы устройства к нам: служб у нас нет.
    if (code == kAttMtuAsk) {
        uint8_t d[3] = {kAttMtu};
        put16(d + 1, kLeMtu);
        send(l, kCidAtt, d, sizeof(d));
        return;
    }
    if ((code & 1u) == 0) {
        if ((code & 0x40u) != 0 || code == kAttConfirm) return; // без ответа
        uint8_t d[5] = {kAttError, code, n >= 3u ? p[1] : uint8_t{0}, n >= 3u ? p[2] : uint8_t{0}, kNotSupported};
        send(l, kCidAtt, d, sizeof(d));
        return;
    }
    if (disc_.link != index(l) || l.stage != Stage::Discover) return;
    const bool error = code == kAttError;
    switch (disc_.ask) {
        case Ask::Mtu:
            if (code == kAttMtu && n >= 3u) {
                const uint16_t theirs = get16(p + 1);
                disc_.mtu             = theirs < kLeMtu ? (theirs < kLeMtuBase ? kLeMtuBase : theirs) : kLeMtu;
            } else if (!error) {
                break;
            }
            le_ask(l, Ask::Services);
            break;
        case Ask::Services:
            if (code == kAttFind && n >= 5u) {
                disc_.first  = get16(p + 1);
                disc_.last   = get16(p + 3);
                disc_.report = kNobody;
                le_ask(l, Ask::Attributes);
            } else if (error) {
                fail(l, Fault::NoHid);
            }
            break;
        case Ask::Attributes:
            if (code == kAttList && n >= 6u) {
                le_attributes(l, p + 1, n - 1u);
            } else if (error) {
                disc_.report = kNobody;
                le_next_report(l, false);
            }
            break;
        case Ask::Refs:
            if (code != kAttRead && !error) break;
            if (!error && n >= 3u) {
                Report& r = l.report[disc_.report];
                r.id      = p[1];
                if (p[2] != kReportInput) r.value = 0;
            }
            le_next_report(l, false);
            break;
        case Ask::Id:
            if (code != kAttByType && !error) break;
            // Длина строки, номер, источник, VID, PID, версия.
            if (!error && n >= 9u) {
                l.vid = get16(p + 5);
                l.pid = get16(p + 7);
            }
            if (disc_.map == 0) {
                fail(l, Fault::NoHid);
            } else {
                le_ask(l, Ask::Map);
            }
            break;
        case Ask::Map: {
            if (code != kAttRead && code != kAttMore && !error) break;
            const uint32_t got = error ? 0 : n - 1u;
            if (disc_.bytes + got > sizeof(disc_.data)) {
                fail(l, Fault::NoHid);
                break;
            }
            std::memcpy(disc_.data + disc_.bytes, p + 1, got);
            disc_.bytes += got;
            if (got == disc_.mtu - 1u) { // ответ полный: есть ещё
                le_ask(l, Ask::Map);
                break;
            }
            described(l, disc_.data, disc_.bytes);
            if (l.stage == Stage::Closing) break;
            disc_.report = kNobody;
            le_next_report(l, true);
            break;
        }
        case Ask::Notify:
            if (code == kAttWritten || error) le_next_report(l, true);
            break;
        default:
            break;
    }
}

} // namespace net::bt
