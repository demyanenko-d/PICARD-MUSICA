// SPDX-License-Identifier: MIT

#include "net/bt/hci.h"

#include <cstring>
#include <iterator>
#include <new>

namespace net::bt {
namespace {

// Команды: группа << 10 | номер.
constexpr uint16_t kInquiry            = 0x0401;
constexpr uint16_t kInquiryCancel      = 0x0402;
constexpr uint16_t kRemoteName         = 0x0419;
constexpr uint16_t kSetEventMask       = 0x0c01;
constexpr uint16_t kReset              = 0x0c03;
constexpr uint16_t kWriteInquiryMode   = 0x0c45;
constexpr uint16_t kWriteSimplePairing = 0x0c56;
constexpr uint16_t kWriteDeviceClass   = 0x0c24;
constexpr uint16_t kWriteLinkPolicy    = 0x080f;
constexpr uint16_t kWriteLeHost        = 0x0c6d;
constexpr uint16_t kReadVersion        = 0x1001;
constexpr uint16_t kReadFeatures       = 0x1003;
constexpr uint16_t kReadBufferSize     = 0x1005;
constexpr uint16_t kReadAddress        = 0x1009;
constexpr uint16_t kLeReadBufferSize   = 0x2002;
constexpr uint16_t kLeSetScanParams    = 0x200b;
constexpr uint16_t kLeSetScanEnable    = 0x200c;

constexpr uint8_t kEvInquiryEnd      = 0x01;
constexpr uint8_t kEvInquiryResult   = 0x02;
constexpr uint8_t kEvRemoteName      = 0x07;
constexpr uint8_t kEvCommandComplete = 0x0e;
constexpr uint8_t kEvCommandStatus   = 0x0f;
constexpr uint8_t kEvInquiryRssi     = 0x22;
constexpr uint8_t kEvInquiryExtended = 0x2f;
constexpr uint8_t kEvLe              = 0x3e;
constexpr uint8_t kLeAdvertising     = 0x02;

constexpr uint32_t kReplyUs   = 2000000;
constexpr uint8_t kTries      = 3;
constexpr uint8_t kNeeded     = 5;       // первые команды запуска, без них адаптер не работает
constexpr uint8_t kSilentMax  = 2;       // молчит на столько следующих подряд - завис
constexpr uint8_t kQueueMax   = 5;       // то же в работе: на просьбу проверить ключ Barrot молчит и трижды
constexpr uint32_t kQuietUs   = 5000000; // событий нет столько - проверка, жив ли адаптер
constexpr uint32_t kInquiryUs = 8000000; // сам поиск 5.12 с, дальше - событие потеряно
constexpr uint32_t kLeScanUs  = 5000000;
constexpr uint32_t kNameUs    = 7000000; // адаптер сдаётся сам через 5.12 с
constexpr uint8_t kInquiryLen = 4;       // по 1.28 с
constexpr uint8_t kRounds     = 2;

enum class For : uint8_t { All, Classic, Le };

struct Command {
    uint16_t opcode;
    For who;
    uint8_t bytes;
    uint8_t data[8];
};

constexpr Command kStartList[] = {
    {kReset, For::All, 0, {}},
    {kReadVersion, For::All, 0, {}},
    {kReadFeatures, For::All, 0, {}},
    {kReadAddress, For::All, 0, {}},
    {kReadBufferSize, For::All, 0, {}},
    // Разряды 0-47, сопряжение 48-53 и 58 (код для клавиатуры), события LE 61.
    {kSetEventMask, For::All, 8, {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x3f, 0x24}},
    {kWriteInquiryMode, For::Classic, 1, {2}}, // ответы поиска с уровнем и именем
    {kWriteSimplePairing, For::Classic, 1, {1}},
    {kWriteDeviceClass, For::Classic, 3, {0x04, 0x01, 0x00}}, // настольный компьютер
    {kWriteLinkPolicy, For::Classic, 2, {0x05, 0}},           // смена ролей и сон sniff
    {kWriteLeHost, For::Le, 2, {1, 0}},
    {kLeReadBufferSize, For::Le, 0, {}},
};

constexpr Command kSearchList[] = {
    {kInquiry, For::Classic, 5, {0x33, 0x8b, 0x9e, kInquiryLen, 0}}, // код общего поиска 0x9E8B33
    {kInquiryCancel, For::Classic, 0, {}},
    // Поиск с запросом имени; период и окно по 10 мс (единица 0.625 мс).
    {kLeSetScanParams, For::Le, 7, {1, 0x10, 0, 0x10, 0, 0, 0}},
    {kLeSetScanEnable, For::Le, 2, {1, 0}},
    {kLeSetScanEnable, For::Le, 2, {0, 0}},
};

uint16_t get16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | p[1] << 8);
}

uint32_t get24(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | p[1] << 8 | p[2] << 16);
}

// Старший класс 5 - ввод; разряды 6-7 - клавиатура и мышь, 2-5 - прочее.
DeviceKind kind_by_cod(uint32_t cod) {
    if ((cod >> 8 & 0x1fu) != 5u) return DeviceKind::Other;
    switch (cod >> 6 & 3u) {
        case 1:
            return DeviceKind::Keyboard;
        case 2:
            return DeviceKind::Mouse;
        case 3:
            return DeviceKind::KeyboardMouse;
        default:
            break;
    }
    const uint32_t minor = cod >> 2 & 0xfu;
    return minor == 1u || minor == 2u ? DeviceKind::Gamepad : DeviceKind::Hid;
}

DeviceKind kind_by_appearance(uint16_t a) {
    switch (a) {
        case 0x03c1:
            return DeviceKind::Keyboard;
        case 0x03c2:
            return DeviceKind::Mouse;
        case 0x03c3:
        case 0x03c4:
            return DeviceKind::Gamepad;
        default:
            return a >> 6 == 0x03c0u >> 6 ? DeviceKind::Hid : DeviceKind::Other;
    }
}

} // namespace

const char* kind_name(DeviceKind k) {
    static const char* const kNames[] = {"other", "keyboard", "mouse", "keyboard+mouse", "gamepad", "hid"};
    return kNames[static_cast<uint8_t>(k)];
}

void read_ad_fields(Device& d, const uint8_t* p, uint32_t n) {
    constexpr uint8_t kUuids16Part = 0x02, kUuids16 = 0x03, kShortName = 0x08, kName = 0x09, kAppearance = 0x19;
    constexpr uint16_t kHidService = 0x1812;
    while (n >= 2u && p[0] != 0 && p[0] < n) {
        const uint8_t type  = p[1];
        const uint8_t* data = p + 2;
        const uint32_t len  = p[0] - 1u;
        if (type == kName || (type == kShortName && d.name[0] == 0)) {
            const uint32_t take = len < sizeof(d.name) - 1u ? len : sizeof(d.name) - 1u;
            std::memcpy(d.name, data, take);
            d.name[take] = 0;
        } else if (type == kAppearance && len >= 2u) {
            d.appearance = get16(data);
            if (const DeviceKind k = kind_by_appearance(d.appearance); k != DeviceKind::Other) d.kind = k;
        } else if (type == kUuids16 || type == kUuids16Part) {
            for (uint32_t i = 0; i + 1u < len; i += 2u) {
                if (get16(data + i) == kHidService && d.kind == DeviceKind::Other) d.kind = DeviceKind::Hid;
            }
        }
        n -= p[0] + 1u;
        p += p[0] + 1u;
    }
}

void Hci::start(const HciPort& port, uint32_t now_us) {
    new (this) Hci{};
    port_     = port;
    now_us_   = now_us;
    state_    = State::Start;
    heard_us_ = now_us;
}

bool Hci::search() {
    if (state_ != State::Idle) return false;
    devices_    = 0;
    next_       = 0;
    tries_      = 0;
    round_      = 0;
    inquiry_on_ = scan_on_ = false;
    stop_                  = false;
    state_                 = State::Search;
    return true;
}

// Команда i списка не нужна: другой вид связи, поиск остановлен или уже кончился.
bool Hci::skip(uint32_t i) const {
    const Command& c = (state_ == State::Start ? kStartList : kSearchList)[i];
    if ((c.who == For::Classic && !info_.classic) || (c.who == For::Le && !info_.le)) return true;
    if (state_ == State::Start) return false;
    if (c.opcode == kInquiryCancel) return !inquiry_on_;
    if (c.opcode == kLeSetScanEnable && c.data[0] == 0) return !scan_on_;
    return stop_;
}

bool Hci::send(uint16_t opcode, const uint8_t* data, uint32_t n) {
    uint8_t out[3 + 16];
    out[0] = static_cast<uint8_t>(opcode);
    out[1] = static_cast<uint8_t>(opcode >> 8);
    out[2] = static_cast<uint8_t>(n);
    std::memcpy(out + 3, data, n);
    if (!port_.command(port_.self, out, 3u + n)) return false;
    sent_us_ = now_us_;
    return true;
}

bool Hci::queue(uint16_t opcode, const uint8_t* data, uint32_t n) {
    if (!ready() || queued_ == kQueue || n > sizeof(Queued::data) - 3u) return false;
    Queued& q = queue_[(queue_at_ + queued_++) % kQueue];
    q.bytes   = static_cast<uint8_t>(3u + n);
    q.data[0] = static_cast<uint8_t>(opcode);
    q.data[1] = static_cast<uint8_t>(opcode >> 8);
    q.data[2] = static_cast<uint8_t>(n);
    if (n != 0) std::memcpy(q.data + 3, data, n);
    return true;
}

// Без ответа на прошлую команду следующая не уходит.
void Hci::queue_step() {
    if (open_ != 0 && now_us_ - open_us_ >= kReplyUs) {
        const uint16_t opcode = open_;
        open_                 = 0;
        port_.done(port_.self, opcode, kNoReply, nullptr, 0);
        // Проверка вдвое весомее: её ответ ничего не ждёт.
        silent_ += opcode == kReadBufferSize ? 2 : 1;
        if (silent_ >= kQueueMax) {
            fail(opcode);
            return;
        }
    }
    if (open_ != 0 || queued_ == 0 || wait_ == Wait::Reply) return;
    const Queued& q = queue_[queue_at_];
    if (!port_.command(port_.self, q.data, q.bytes)) return;
    open_     = get16(q.data);
    open_us_  = now_us_;
    queue_at_ = static_cast<uint8_t>((queue_at_ + 1u) % kQueue);
    --queued_;
}

// Устройству ввода Classic без имени - запрос имени, каждому один раз.
bool Hci::ask_name() {
    if (stop_) return false;
    for (uint32_t i = 0; i < devices_; ++i) {
        Device& d = device_[i];
        if (d.le || d.kind == DeviceKind::Other || d.name[0] != 0 || d.name_asked) continue;
        uint8_t data[10] = {};
        std::memcpy(data, d.addr, 6);
        data[6] = d.page_scan;
        data[8] = static_cast<uint8_t>(d.clock_offset);
        data[9] = static_cast<uint8_t>(d.clock_offset >> 8);
        if (send(kRemoteName, data, sizeof(data))) {
            d.name_asked = true;
            wait_        = Wait::Name;
        }
        return true;
    }
    return false;
}

// Событие: состояние, адрес, имя до 248 байт с нулём.
void Hci::remote_name(const uint8_t* p, uint32_t n) {
    if (wait_ == Wait::Name) wait_ = Wait::None;
    if (n < 8u || p[0] != 0) return;
    for (uint32_t i = 0; i < devices_; ++i) {
        Device& d = device_[i];
        if (d.le || std::memcmp(d.addr, p + 1, 6) != 0) continue;
        const uint32_t len = n - 7u < sizeof(d.name) - 1u ? n - 7u : sizeof(d.name) - 1u;
        std::memcpy(d.name, p + 7, len);
        d.name[len] = 0;
        return;
    }
}

void Hci::end_list() {
    const bool start = state_ == State::Start;
    if (!start && !stop_ && ++round_ < kRounds) {
        next_ = 0;
        return;
    }
    state_  = State::Idle;
    silent_ = 0;
    if (start) {
        port_.ready(port_.self, true, 0);
    } else {
        port_.search_end(port_.self);
    }
}

void Hci::next_command() {
    if (state_ == State::Search && !inquiry_on_ && !scan_on_ && ask_name()) return;
    const bool start         = state_ == State::Start;
    const Command* const lst = start ? kStartList : kSearchList;
    const uint32_t count     = start ? std::size(kStartList) : std::size(kSearchList);
    while (next_ < count && skip(next_)) {
        ++next_;
    }
    if (next_ == count) {
        end_list();
    } else if (send(lst[next_].opcode, lst[next_].data, lst[next_].bytes)) {
        wait_ = Wait::Reply;
    }
}

void Hci::step(uint32_t now_us) {
    now_us_ = now_us;
    if (state_ == State::Idle && queue_empty() && now_us - heard_us_ >= kQuietUs) queue(kReadBufferSize);
    if (ready()) queue_step();
    if (state_ != State::Start && state_ != State::Search) return;
    const uint32_t passed = now_us - sent_us_;
    switch (wait_) {
        case Wait::None:
            if (open_ == 0) next_command();
            break;
        case Wait::Reply:
            if (passed < kReplyUs) break;
            no_reply();
            break;
        case Wait::Inquiry:
        case Wait::LeScan:
            if (stop_ || passed >= (wait_ == Wait::Inquiry ? kInquiryUs : kLeScanUs)) wait_ = Wait::None;
            break;
        case Wait::Name:
            if (passed >= kNameUs) wait_ = Wait::None;
            break;
    }
}

// Команда уходит снова. Молчание на необязательную команду запуска - не
// отказ адаптера: запуск идёт дальше.
void Hci::no_reply() {
    wait_ = Wait::None;
    if (++tries_ < kTries) return;
    const bool start      = state_ == State::Start;
    const uint16_t opcode = (start ? kStartList : kSearchList)[next_].opcode;
    if (!start || next_ < kNeeded || ++silent_ == kSilentMax) {
        fail(opcode);
        return;
    }
    ++next_;
    tries_ = 0;
    port_.refused(port_.self, opcode, kNoReply);
}

void Hci::fail(uint16_t opcode) {
    state_ = State::Dead;
    port_.ready(port_.self, false, opcode);
}

// Ответ на команду, которую ждали.
void Hci::finished(uint16_t opcode, uint8_t status, const uint8_t* p, uint32_t n) {
    if (opcode == open_ && opcode != 0) {
        open_   = 0;
        silent_ = 0;
        port_.done(port_.self, opcode, status, p, n);
        return;
    }
    const bool start = state_ == State::Start;
    if (wait_ == Wait::Name && opcode == kRemoteName && status != 0) wait_ = Wait::None;
    if ((!start && state_ != State::Search) || wait_ != Wait::Reply) return;
    const Command& c = (start ? kStartList : kSearchList)[next_];
    if (c.opcode != opcode) return;
    ++next_;
    tries_  = 0;
    silent_ = 0;
    wait_   = Wait::None;
    if (status != 0) {
        // Останавливать нечего: поиск уже кончился сам.
        if (opcode == kInquiryCancel) inquiry_on_ = false;
        if (opcode == kLeSetScanEnable) scan_on_ = false;
        port_.refused(port_.self, opcode, status);
        return;
    }
    if (start) {
        answer(opcode, p, n);
    } else if (opcode == kInquiry) {
        wait_       = Wait::Inquiry;
        inquiry_on_ = true;
    } else if (opcode == kInquiryCancel) {
        inquiry_on_ = false;
    } else if (opcode == kLeSetScanEnable) {
        scan_on_ = c.data[0] == 1;
        if (scan_on_) wait_ = Wait::LeScan;
    }
    sent_us_ = now_us_;
}

// p - за байтом состояния.
void Hci::answer(uint16_t opcode, const uint8_t* p, uint32_t n) {
    if (opcode == kReadVersion && n >= 8u) {
        info_.hci_version    = p[0];
        info_.hci_revision   = get16(p + 1);
        info_.company        = get16(p + 4);
        info_.lmp_subversion = get16(p + 6);
    } else if (opcode == kReadFeatures && n >= 8u) {
        info_.classic = (p[4] & 0x20u) == 0;
        info_.le      = (p[4] & 0x40u) != 0;
    } else if (opcode == kReadAddress && n >= 6u) {
        std::memcpy(info_.addr, p, 6);
    } else if (opcode == kReadBufferSize && n >= 7u) {
        info_.acl_bytes   = get16(p);
        info_.acl_packets = get16(p + 3);
    } else if (opcode == kLeReadBufferSize && n >= 3u) {
        info_.le_bytes   = get16(p);
        info_.le_packets = p[2];
    }
}

void Hci::packet(const uint8_t* p, uint32_t n, uint32_t packet_bytes) {
    if (state_ == State::Off || n == 0) return;
    // У части чипов Barrot за событием идёт лишний байт, иногда отдельным
    // пакетом: заголовок события - два байта, один байт событием не бывает.
    if (event_bytes_ == 0 && n < 2u) {
        ++surplus_;
        return;
    }
    const uint32_t room = sizeof(event_) - event_bytes_;
    const uint32_t take = n < room ? n : room;
    std::memcpy(event_ + event_bytes_, p, take);
    event_bytes_        += take;
    const uint32_t want  = 2u + event_[1];
    if (event_bytes_ >= want) {
        if (event_bytes_ > want || take < n) ++surplus_;
        event_bytes_ = 0;
        event(event_[0], event_ + 2, want - 2u);
    } else if (n < packet_bytes) {
        ++broken_;
        event_bytes_ = 0;
    }
}

void Hci::event(uint8_t code, const uint8_t* p, uint32_t n) {
    heard_us_ = now_us_;
    switch (code) {
        case kEvCommandComplete:
            if (n >= 4u) finished(get16(p + 1), p[3], p + 4, n - 4u);
            break;
        case kEvCommandStatus:
            if (n >= 4u) finished(get16(p + 2), p[0], nullptr, 0);
            break;
        case kEvInquiryEnd:
            inquiry_on_ = false;
            if (wait_ == Wait::Inquiry) wait_ = Wait::None;
            break;
        case kEvRemoteName:
            remote_name(p, n);
            break;
        case kEvInquiryResult:
        case kEvInquiryRssi:
        case kEvInquiryExtended:
            inquiry_result(code, p, n);
            break;
        case kEvLe:
            if (n >= 1u && p[0] == kLeAdvertising) {
                le_reports(p + 1, n - 1u);
                break;
            }
            [[fallthrough]];
        default:
            port_.event(port_.self, code, p, n);
            break;
    }
}

// Ответ - 14 байт: адрес 6, порядок опроса, резерв, класс 3, часы 2,
// уровень; у события без уровня резерв на байт длиннее.
void Hci::inquiry_result(uint8_t code, const uint8_t* p, uint32_t n) {
    constexpr uint32_t kRow = 14;
    const bool rssi         = code != kEvInquiryResult;
    const uint32_t count    = n != 0 ? p[0] : 0;
    for (uint32_t i = 0, at = 1; i < count && at + kRow <= n; ++i, at += kRow) {
        const uint8_t* const row = p + at;
        Device* const d          = device_for(row, false, 0);
        if (d == nullptr) return;
        d->cod = get24(row + (rssi ? 8 : 9));
        // Порядок опроса - байт 6, часы - перед уровнем или последними.
        d->page_scan    = row[6];
        d->clock_offset = static_cast<uint16_t>(get16(row + (rssi ? 11 : 12)) | 0x8000u);
        if (rssi) d->rssi = static_cast<int8_t>(row[13]);
        d->kind = kind_by_cod(d->cod);
        if (code == kEvInquiryExtended) {
            read_ad_fields(*d, row + kRow, n - at - kRow);
            return; // в таком событии ответ всегда один
        }
    }
}

// Отчёт: вид, вид адреса, адрес 6, длина, поля, уровень.
void Hci::le_reports(const uint8_t* p, uint32_t n) {
    const uint32_t count = n != 0 ? p[0] : 0;
    for (uint32_t i = 0, at = 1; i < count && at + 10u <= n; ++i) {
        const uint8_t* const row = p + at;
        const uint32_t len       = row[8];
        if (at + 10u + len > n) return;
        if (Device* const d = device_for(row + 2, true, row[1]); d != nullptr) {
            d->rssi = static_cast<int8_t>(row[9 + len]);
            read_ad_fields(*d, row + 9, len);
        }
        at += 10u + len;
    }
}

Device* Hci::device_for(const uint8_t* addr, bool le, uint8_t addr_type) {
    for (uint32_t i = 0; i < devices_; ++i) {
        Device& d = device_[i];
        if (d.le == le && d.addr_type == addr_type && std::memcmp(d.addr, addr, 6) == 0) return &d;
    }
    // В полном списке новое занимает место самого слабого из прочих; после
    // остановки поиска номера уже не меняются.
    Device* to = devices_ < kMaxDevices ? &device_[devices_] : nullptr;
    for (uint32_t i = 0; devices_ == kMaxDevices && !stop_ && i < devices_; ++i) {
        Device& d = device_[i];
        if (d.kind == DeviceKind::Other && (to == nullptr || d.rssi < to->rssi)) to = &d;
    }
    if (to == nullptr) return nullptr;
    if (devices_ < kMaxDevices) ++devices_;
    Device& d = *to;
    d         = Device{};
    std::memcpy(d.addr, addr, 6);
    d.le        = le;
    d.addr_type = addr_type;
    return &d;
}

} // namespace net::bt
