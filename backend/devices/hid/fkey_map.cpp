// SPDX-License-Identifier: MIT
#include "devices/hid/fkey_map.h"

#include <cstring>

namespace devices::hid {
namespace {

constexpr uint8_t kHidF1 = 0x3a; // F1..F12 подряд

// Байт первого слота клавиш в отчёте вместе с номером.
uint32_t slots_at(const KeyboardMap& k) {
    return (k.report_id != 0 ? 1u : 0u) + k.slot_bit_offset / 8u;
}

// Мультимедиа бывает только у клавиатур с номерами отчётов.
bool usable(const ReportMap& map, uint16_t len) {
    const KeyboardMap& k = map.keyboard;
    return len != 0 && k.report_id != 0 && k.present() && k.slot_bit_size == 8 && k.slot_bit_offset % 8u == 0;
}

} // namespace

uint16_t fkey_code(const uint8_t* report, uint32_t len) {
    uint32_t hash = 2166136261u; // FNV-1a
    uint8_t any   = 0;
    for (uint32_t i = 0; i < len; ++i) {
        hash = (hash ^ report[i]) * 16777619u;
        if (i != 0) any |= report[i];
    }
    if (any == 0) return 0;
    const auto code = static_cast<uint16_t>(hash >> 16 ^ hash);
    return code != 0 ? code : uint16_t{1};
}

const uint8_t* FKeyRemap::compose(const KeyboardMap& k, uint16_t& len) {
    const uint32_t at  = slots_at(k);
    const uint32_t end = at + k.slot_count;
    if (end > kMaxBytes) return nullptr;
    if (bytes_ < end) { // клавиш ещё не нажимали
        last_[0] = k.report_id;
        bytes_   = static_cast<uint8_t>(end);
    }
    std::memcpy(out_, last_, bytes_);
    len = bytes_;
    if (held_ == 0) return out_;
    uint32_t slot = at;
    while (slot + 1u < end && out_[slot] != 0) {
        ++slot;
    }
    out_[slot] = held_;
    return out_;
}

const uint8_t* FKeyRemap::report(const ReportMap& map, const uint16_t* codes, const uint8_t* p, uint16_t& len) {
    if (!usable(map, len)) return p;
    if (p[0] == map.keyboard.report_id) {
        if (len > kMaxBytes) return p;
        std::memcpy(last_, p, len);
        bytes_ = static_cast<uint8_t>(len);
        if (held_ == 0) return p;
    } else {
        const uint16_t code = fkey_code(p, len);
        uint8_t now         = 0;
        for (uint32_t i = 0; code != 0 && i < kFKeys; ++i) {
            if (codes[i] == code) now = static_cast<uint8_t>(kHidF1 + i);
        }
        if (now == held_ || (now == 0 && code != 0)) return p;
        held_ = now;
    }
    const uint8_t* const mine = compose(map.keyboard, len);
    return mine != nullptr ? mine : p;
}

void FKeySetup::accept(Key k, uint16_t code) {
    note_       = Note::None;
    codes_[at_] = code;
    key_[at_++] = k;
}

void FKeySetup::skip() {
    if (active_ && !done()) accept(Key::Skipped, 0);
}

bool FKeySetup::report(const ReportMap& map, const uint8_t* p, uint16_t len) {
    if (!active_ || done() || !usable(map, len)) return false;
    if (p[0] != map.keyboard.report_id) {
        const uint16_t code = fkey_code(p, len);
        const bool fresh    = code != 0 && !held_;
        held_               = code != 0;
        if (!fresh) return false;
        for (uint32_t i = 0; i < at_; ++i) {
            if (codes_[i] == code) {
                note_ = Note::Used;
                return false;
            }
        }
        accept(Key::Set, code);
        return false;
    }
    uint8_t code = 0;
    for (uint8_t s = 0; s < map.keyboard.slot_count && code == 0; ++s) {
        report_key_read(map.keyboard, s, p, len, code);
    }
    if (code == 0) {
        held_ = false;
        return false;
    }
    // Ответы на вопрос: Enter, Esc, забой, пробел, стрелки.
    constexpr uint8_t kEnter = 0x28, kBackspace = 0x2a, kSpace = 0x2c, kRight = 0x4f, kUp = 0x52;
    if ((code >= kEnter && code <= kBackspace) || code == kSpace || (code >= kRight && code <= kUp)) return false;
    if (held_) return true;
    held_ = true;
    if (code == kHidF1 + at_) {
        accept(Key::Own, 0);
    } else {
        note_ = Note::Ordinary;
    }
    return true;
}

} // namespace devices::hid
