// SPDX-License-Identifier: MIT
#include "devices/hid/logitech_fn.h"

#include "platform/log.h"

namespace devices::hid {
namespace {

constexpr uint16_t kVid       = 0x046d;
constexpr uint8_t kShort      = 0x10;
constexpr uint8_t kLong       = 0x11;
constexpr uint8_t kSelf       = 0xff; // сама клавиатура, без приёмника
constexpr uint8_t kError      = 0xff; // на месте номера функции
constexpr uint8_t kErrorOld   = 0x8f; // то же у HID++ 1.0
constexpr uint8_t kMark       = 0x0b; // метка наших запросов
constexpr uint8_t kGet        = 0x00;
constexpr uint8_t kSet        = 0x10;
constexpr uint8_t kPlainFirst = 0x00; // без Fn - F1-F12
constexpr uint8_t kThisHost   = 0xff;
constexpr uint8_t kTries      = 3;
constexpr uint32_t kAnswerUs  = 1000000;

// Обмен ролями Fn, от новых моделей к старым. У моделей на несколько
// компьютеров первым параметром идёт номер компьютера.
struct Feature {
    uint16_t id;
    bool host;
};
constexpr Feature kFeatures[]    = {{0x40a3, true}, {0x40a2, false}, {0x40a0, false}};
constexpr uint8_t kFeaturesCount = sizeof(kFeatures) / sizeof(kFeatures[0]);

} // namespace

void LogitechFn::go(Step s) {
    step_  = s;
    tries_ = 0;
    sent_  = false;
}

void LogitechFn::start(uint16_t vid, uint32_t now_us) {
    feature_ = 0;
    index_   = 0;
    us_      = now_us;
    go(vid == kVid ? Step::Find : Step::Off);
}

void LogitechFn::next_feature() {
    if (++feature_ < kFeaturesCount) {
        go(Step::Find);
        return;
    }
    debug_log("usb: logitech keyboard has no Fn switch\n");
    go(Step::Off);
}

bool LogitechFn::next(uint32_t now_us, uint8_t (&out)[kReportBytes]) {
    if (step_ == Step::Off || (sent_ && now_us - us_ < kAnswerUs)) return false;
    if (tries_++ == kTries) {
        debug_log("usb: logitech keyboard did not answer about the Fn switch\n");
        go(Step::Off);
        return false;
    }
    sent_            = true;
    us_              = now_us;
    const Feature& f = kFeatures[feature_];
    out[0]           = kShort;
    out[1]           = kSelf;
    out[2]           = step_ == Step::Find ? uint8_t{0} : index_;
    out[3]           = static_cast<uint8_t>((step_ == Step::Set ? kSet : kGet) | kMark);
    out[4] = out[5] = out[6] = 0;
    if (step_ == Step::Find) {
        out[4] = static_cast<uint8_t>(f.id >> 8);
        out[5] = static_cast<uint8_t>(f.id);
    } else {
        uint32_t at = 4;
        if (f.host) out[at++] = kThisHost;
        if (step_ == Step::Set) out[at] = kPlainFirst;
    }
    return true;
}

void LogitechFn::report(const uint8_t* p, uint32_t n) {
    if (step_ == Step::Off || !sent_ || n < kReportBytes || (p[0] != kShort && p[0] != kLong)) return;
    const uint8_t function = step_ == Step::Find ? uint8_t{0} : index_;
    const uint8_t action   = static_cast<uint8_t>((step_ == Step::Set ? kSet : kGet) | kMark);
    if (p[2] == kError || p[2] == kErrorOld) {
        if (p[3] != function || p[4] != action) return;
        debug_logf("usb: logitech Fn switch %04X refused, error %02X\n", kFeatures[feature_].id, p[5]);
        next_feature();
        return;
    }
    if (p[2] == function && p[3] == action) answer(p + 4, n - 4u);
}

void LogitechFn::answer(const uint8_t* params, uint32_t) {
    switch (step_) {
        case Step::Find:
            index_ = params[0];
            if (index_ == 0) { // функции нет
                next_feature();
            } else {
                go(Step::Set);
            }
            break;
        case Step::Set:
            go(Step::Check);
            break;
        case Step::Check: {
            const uint8_t state = params[kFeatures[feature_].host ? 1 : 0];
            debug_logf("usb: logitech Fn switch %04X at %u: F1-F12 %s\n", kFeatures[feature_].id, index_,
                       (state & 1u) == kPlainFirst ? "without Fn" : "still need Fn");
            go(Step::Off);
            break;
        }
        default:
            break;
    }
}

} // namespace devices::hid
