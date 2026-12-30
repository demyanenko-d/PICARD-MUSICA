// SPDX-License-Identifier: MIT
#pragma once

// Сочетания на клавиатуре самой машины, при зажатых Z, X и C:
//
//   0      сброс машины
//   9      NMI
//   0 и 9  Setup Utility
//   8      сброс звука платы
//
// Действует сочетание, которое держали kHoldUs, и только когда отпущены все
// клавиши: иначе их увидит вызванная программа. Ряды матрицы приносит порт:
// он подслушивает чтения порта 0xFE и сам на них не отвечает.
//
// У матрицы без диодов ZXC и 9 читаются как ZXC и 987 в обоих рядах, ZXC и
// 8 - точно так же: такое чтение - 9.

#include <cstdint>

#include "platform/compiler.h"

#include "devices/hid/keyboard.h"

namespace devices::hid {

class HostKeys {
public:
    static constexpr uint32_t kHoldUs = 300000;

    enum class Action : uint8_t { None, Reset, Nmi, SoundReset, Setup };

    // Снимок матрицы: разряд на клавишу ряда, единица - нажата; fresh - ряды,
    // которые машина читала недавно.
    struct Rows {
        uint8_t pressed[kKeyboardRows];
        uint8_t fresh;
    };

    // Звать чаще, чем стареет ряд.
    Action poll(const Rows& rows, uint32_t now);

private:
    Action now_    = Action::None; // нажатое сейчас сочетание
    Action chosen_ = Action::None; // продержалось kHoldUs, ждёт отпускания
    bool spent_    = true;         // до первого отпускания: зажато с включения
    uint32_t from_ = 0;            // когда нажато нынешнее
};

// Матрица по чтениям порта 0xFE. Пишет прерывание, читает виток того же ядра.
//
// KEY-SCAN из ПЗУ выходит на третьей нажатой клавише, а Z, X и C - в первом же
// ряду: до цифр при них он не доходит. Когда машина читает один этот ряд,
// следующее его чтение берёт на себя плата и показывает две клавиши: ПЗУ
// дочитывает до ряда цифр, но и две клавиши без Caps Shift, и третья за ними -
// для него не нажатие.
class MatrixWatch {
public:
    static constexpr uint8_t kTwoKeys = 0xf9; // Z и X

    // Чтение, на которое ответила машина: старшая половина адреса и данные.
    // true - на следующее ответить kTwoKeys.
    SOUNDSINTH_ALWAYS_INLINE bool read(uint8_t high, uint8_t data, uint32_t now) {
        const uint32_t rows = ~static_cast<uint32_t>(high) & 0xffu;
        const uint8_t down  = static_cast<uint8_t>(~data & kKeyboardKeyMask);
        if (rows == 0xffu && down == 0) free_at_ = now;
        if (rows == 0 || (rows & (rows - 1u)) != 0) return false;
        uint32_t r = 0;
        while ((rows >> r & 1u) == 0) {
            ++r;
        }
        down_[r] = down;
        at_[r]   = now;
        if (r != 0) return false;
        if ((down & kZxc) != kZxc) {
            asking_ = false;
            return false;
        }
        for (uint32_t i = 1; i < kBreakRow && !asking_; ++i) {
            if (now - at_[i] < kQuietUs) return false;
        }
        asking_ = true;
        return true;
    }
    HostKeys::Rows rows(uint32_t now) const;

    static constexpr uint8_t kZxc = 0x0e;
    // Ряд SPACE: BASIC проверяет BREAK между сканированиями.
    static constexpr uint32_t kBreakRow = 7;

private:
    // Остальные ряды не читают дольше - машина до них не доходит. Дальше ответ
    // платы - на каждое второе чтение ряда, пока зажаты ZXC.
    static constexpr uint32_t kQuietUs = 30000;
    // Ряд цифр обновляется раз в 40 мс; запас - на ответы, которые не прошли.
    static constexpr uint32_t kStaleUs = 300000;

    volatile uint32_t at_[kKeyboardRows]  = {};
    volatile uint8_t down_[kKeyboardRows] = {}; // единица - нажата
    // Чтение всех рядов разом: какой нажат, не узнать, но "все отпущены" -
    // видно.
    volatile uint32_t free_at_ = 0;
    volatile bool asking_      = false;
};

} // namespace devices::hid
