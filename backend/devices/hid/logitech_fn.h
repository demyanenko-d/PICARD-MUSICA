// SPDX-License-Identifier: MIT
#pragma once

// Верхний ряд клавиатур Logitech: F1-F12 без Fn, мультимедиа - с Fn.
//
// HID++ 2.0: отчёт 0x10, байты - устройство, номер функции в таблице
// клавиатуры, действие (старшие 4 разряда) с меткой запроса, два параметра.
// Номер в таблице у каждой модели свой, его говорит функция 0.

#include <cstdint>

namespace devices::hid {

class LogitechFn {
public:
    static constexpr uint32_t kReportBytes = 7;

    // Клавиатура подключена; чужому изготовителю ничего не шлётся.
    void start(uint16_t vid, uint32_t now_us);
    void stop() { step_ = Step::Off; }
    // Очередной запрос, с номером отчёта. false - слать нечего.
    bool next(uint32_t now_us, uint8_t (&out)[kReportBytes]);
    // Любой отчёт клавиатуры, с номером.
    void report(const uint8_t* p, uint32_t n);

private:
    enum class Step : uint8_t { Off, Find, Set, Check };

    void go(Step s);
    void next_feature();
    void answer(const uint8_t* params, uint32_t n);

    Step step_;
    uint8_t feature_; // место в списке функций
    uint8_t index_;   // номер функции у этой клавиатуры
    uint8_t tries_;
    bool sent_;
    uint32_t us_; // когда отправлен запрос
};

} // namespace devices::hid
