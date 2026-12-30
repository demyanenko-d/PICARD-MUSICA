// SPDX-License-Identifier: MIT
#include "devices/hid/host_keys.h"

namespace devices::hid {
namespace {

using Action = HostKeys::Action;

constexpr uint8_t kRowZxc = 0, kRowDigits = 4;

// Чтения двух рядов при зажатых Z, X и C.
struct Combo {
    uint8_t zxc, digits;
    Action action;
};
constexpr Combo kCombos[] = {
    {0x0e, 0x01, Action::Reset},      // 0
    {0x0e, 0x02, Action::Nmi},        // 9
    {0x0e, 0x04, Action::SoundReset}, // 8
    {0x0e, 0x03, Action::Setup},      // 0 и 9
    // Матрица без диодов: цифра в столбце Z, X или C соединяет ряды.
    {0x0e, 0x0e, Action::Nmi},
    {0x0f, 0x0f, Action::Setup},
};

Action find(const HostKeys::Rows& rows) {
    for (uint8_t r = 0; r < kKeyboardRows; ++r) {
        if (r != kRowZxc && r != kRowDigits && rows.pressed[r] != 0) return Action::None;
    }
    for (const Combo& c : kCombos) {
        if (rows.pressed[kRowZxc] == c.zxc && rows.pressed[kRowDigits] == c.digits) return c.action;
    }
    return Action::None;
}

} // namespace

HostKeys::Rows MatrixWatch::rows(uint32_t now) const {
    // Прерывание могло прийти после того, как взято now.
    now += 1000;
    HostKeys::Rows out{};
    const uint32_t free_age = now - free_at_;
    for (uint32_t r = 0; r < kKeyboardRows; ++r) {
        const uint32_t age = now - at_[r];
        if (age >= kStaleUs && free_age >= kStaleUs) continue;
        out.fresh = static_cast<uint8_t>(out.fresh | 1u << r);
        if (age <= free_age) out.pressed[r] = down_[r];
    }
    return out;
}

Action HostKeys::poll(const Rows& rows, uint32_t now) {
    constexpr uint8_t kNeed = 1u << kRowZxc | 1u << kRowDigits;
    // Клавиатуру не читают: отпускания не увидеть, сочетание отменяется.
    if ((rows.fresh & kNeed) != kNeed) {
        now_    = Action::None;
        chosen_ = Action::None;
        spent_  = true;
        return Action::None;
    }
    if (rows.pressed[kRowZxc] == 0 && rows.pressed[kRowDigits] == 0) {
        const Action out = spent_ ? Action::None : chosen_;
        now_             = Action::None;
        chosen_          = Action::None;
        spent_           = false;
        return out;
    }
    const Action a = find(rows);
    if (a != now_) {
        now_  = a;
        from_ = now;
    }
    // Клавиши отпускают не разом: после 0 и 9 остаток из одной цифры - не
    // новое сочетание.
    if (a != Action::None && chosen_ != Action::Setup && now - from_ >= kHoldUs) chosen_ = a;
    return Action::None;
}

} // namespace devices::hid
