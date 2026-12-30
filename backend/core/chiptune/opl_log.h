// SPDX-License-Identifier: MIT
#pragma once

// Запись регистров OPL2 и OPL3 в журнал VGM для трекеров под AdLib: повтор
// значения в журнал не идёт. Проигрыватели трекеров гасят и берут ноту в
// одном тике; чипу между ними нужен хотя бы один отсчёт, железу его давали
// записи регистров.

#include <cstdint>

#include "core/chiptune/chiptune_log.h"

namespace soundsinth::chiptune {

class OplLog {
public:
    static constexpr uint32_t kRegs = 0x200;
    enum class Chip : uint8_t { Opl2, DualOpl2, Opl3 };

    void start(detail::Writer& w, Chip chip) {
        w_    = &w;
        chip_ = chip;
    }
    uint8_t get(uint32_t reg) const { return regs_[reg]; }
    // reg - 9 разрядов: 0x100 и выше - второй банк OPL3 или второй OPL2.
    void put(uint32_t reg, uint8_t v) {
        const uint8_t was = regs_[reg];
        if (was == v || (reg >= 0x100 && chip_ == Chip::Opl2)) return;
        regs_[reg] = v;
        key(reg, was, v);
        const uint8_t second = static_cast<uint8_t>(reg >> 8);
        w_->put3(chip_ == Chip::Opl3 ? static_cast<uint8_t>(vgm::fmt::kCmdOpl3 + second)
                 : second == 0       ? vgm::fmt::kCmdOpl2
                                     : vgm::fmt::kCmdOpl2Second,
                 static_cast<uint8_t>(reg), v);
    }
    // Конец тика длиной period отсчётов 44100 Гц в 1/65536.
    void tick(uint32_t period) {
        rest_            += period;
        const uint32_t n  = static_cast<uint32_t>(rest_ >> 16);
        rest_            &= 0xffffu;
        if (n > spent_) w_->wait(n - spent_);
        samples_ += n > spent_ ? n : spent_;
        spent_    = 0;
        off_      = 0;
    }
    uint32_t samples() const { return samples_; }

private:
    // Нота, погашенная и взятая в одном тике: между ними - отсчёт.
    void key(uint32_t reg, uint8_t was, uint8_t v) {
        const uint32_t low = reg & 0xffu;
        uint32_t fall = 0, rise = 0; // разряды: каналы 0-8 и 9-17, барабаны
        if (low >= 0xb0 && low <= 0xb8) {
            const uint32_t bit = 1u << ((low & 15u) + (reg >= 0x100 ? 9u : 0u));
            if (((was ^ v) & 0x20u) != 0) ((v & 0x20u) != 0 ? rise : fall) = bit;
        } else if (reg == 0xbd) {
            fall = (was & ~v & 0x1fu) << 18;
            rise = (v & ~was & 0x1fu) << 18;
        }
        off_ |= fall;
        if ((off_ & rise) == 0) return;
        w_->wait(1);
        ++spent_;
        off_ = 0;
    }

    detail::Writer* w_   = nullptr;
    uint64_t rest_       = 0; // время до конца тика, отсчёты в 1/65536
    uint32_t samples_    = 0;
    uint32_t spent_      = 0; // отсчётов тика ушло на паузы между записями
    uint32_t off_        = 0; // погашенное в этот момент журнала
    Chip chip_           = Chip::Opl2;
    uint8_t regs_[kRegs] = {};
};

} // namespace soundsinth::chiptune
