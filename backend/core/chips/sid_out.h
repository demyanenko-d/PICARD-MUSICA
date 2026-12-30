// SPDX-License-Identifier: MIT
#pragma once

// Выход SID: внешняя цепь C64 и прореживание шагов чипа до частоты выхода,
// по одному на сторону. Чипы стороны складываются до цепи, она линейная.
// Прореживание - две ступени: вдвое коротким КИХ, затем КИХ в точном месте
// отсчёта между шагами.

#include <algorithm>
#include <cstdint>

#include "core/chips/sid_chip.h"

namespace soundsinth::chips {

class SidOut {
public:
    static constexpr uint32_t kHalfTaps = 6;  // КИХ первой ступени, шагов
    static constexpr uint32_t kTaps     = 48; // и второй, пар шагов

    // sides - сторон: одна идёт в оба выхода.
    void init(uint32_t clock, uint32_t rate, uint32_t sides);
    uint32_t clock() const { return clock_; }
    SidBus& bus() { return bus_; }
    // Такт чипов: cycle от начала следующего отсчёта выхода.
    uint32_t at(uint32_t cycle) const { return next_cycle_ + std::min(cycle, SidBus::kLate * SidChip::kStep - kPair); }
    // Прибавить n отсчётов выхода (шкала int16) с усилением.
    void render(SidChip* chips, uint32_t count, int32_t* l, int32_t* r, uint32_t n, int32_t gain);

private:
    static constexpr uint32_t kBatch = 20; // отсчётов выхода разом
    static constexpr uint32_t kPair  = 2 * SidChip::kStep;
    static constexpr uint32_t kHist  = 192;

    struct Side {
        float lp = 0, hp = 0;
        int16_t tail[kHalfTaps - 2] = {}; // последние шаги первой ступени
        int16_t hist[kHist]         = {}; // пары шагов
    };

    void next();
    void take(uint32_t end);

    SidBus bus_;
    Side side_[2];
    uint32_t sides_      = 1;
    uint32_t next_cycle_ = 0; // такт следующего отсчёта выхода
    uint32_t next_rem_   = 0; // и доля такта, 1/rate_
    uint32_t cycle_step_ = 0; // тактов на отсчёт: целая часть и остаток
    uint32_t rem_step_   = 0;
    uint32_t place_step_ = 0; // место отсчёта в строках КИХ на 1/rate_ такта
    uint32_t rate_       = 0;
    uint32_t clock_      = 0;
    uint32_t hist_at_    = kTaps; // за последней парой
    uint32_t settle_     = 1000;  // шагов после включения, пока цепь берёт уровень покоя
    float lp_k_ = 0, hp_k_ = 0;
};

} // namespace soundsinth::chips
