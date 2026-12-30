// SPDX-License-Identifier: MIT
#pragma once

// Верхний ряд клавиатуры, который без Fn шлёт мультимедиа: его отчёты
// становятся нажатиями F1-F12. Какая клавиша что шлёт, дескриптор не говорит -
// это узнаёт настройка, где клавиши нажимают по очереди.

#include <cstdint>

#include "devices/hid/report_map.h"

namespace devices::hid {

inline constexpr uint32_t kFKeys = 12;

// Код отчёта целиком, с номером: у одних моделей клавиша - разряд, у других -
// число. 0 - ничего не нажато.
uint16_t fkey_code(const uint8_t* report, uint32_t len);

// Отчёты одной клавиатуры: известный код - отчёт клавиш с F1-F12 в нём.
class FKeyRemap {
public:
    void reset() { *this = FKeyRemap{}; }
    // codes - kFKeys кодов, 0 - клавиша не переназначена. Возвращает отчёт для
    // разбора: принятый или свой, живущий до следующего вызова.
    const uint8_t* report(const ReportMap& map, const uint16_t* codes, const uint8_t* p, uint16_t& len);

private:
    static constexpr uint32_t kMaxBytes = 24;

    const uint8_t* compose(const KeyboardMap& k, uint16_t& len);

    uint8_t last_[kMaxBytes] = {}; // последний отчёт клавиш
    uint8_t out_[kMaxBytes]  = {};
    uint8_t bytes_           = 0;
    uint8_t held_            = 0; // код HID зажатой F, 0 - нет
};

// Настройка: ждёт F1, F2 ... F12 по очереди.
class FKeySetup {
public:
    enum class Key : uint8_t { Wait, Own, Set, Skipped }; // Own - шлёт F сама
    enum class Note : uint8_t { None, Used, Ordinary };   // почему нажатие не принято

    void start() { *this = FKeySetup{true}; }
    void stop() { active_ = false; }
    bool active() const { return active_; }
    bool done() const { return at_ == kFKeys; }
    uint8_t at() const { return at_; }
    Note note() const { return note_; }
    Key key(uint32_t i) const { return key_[i]; }
    const uint16_t* codes() const { return codes_; }

    void skip();
    // Отчёт клавиатуры. true - он про ответ на вопрос, дальше не идёт.
    bool report(const ReportMap& map, const uint8_t* p, uint16_t len);

    FKeySetup() = default;

private:
    explicit FKeySetup(bool active) : active_(active) {}
    void accept(Key k, uint16_t code);

    uint16_t codes_[kFKeys] = {};
    Key key_[kFKeys]        = {};
    uint8_t at_             = 0;
    Note note_              = Note::None;
    bool active_            = false;
    bool held_              = false; // принятое ещё не отпущено
};

} // namespace devices::hid
