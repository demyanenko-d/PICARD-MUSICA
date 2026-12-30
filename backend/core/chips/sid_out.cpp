// SPDX-License-Identifier: MIT
#include "core/chips/sid_out.h"

#include <algorithm>
#include <cmath>
#include <new>

#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "util/dual_mac.h"
#include "util/saturate.h"

namespace soundsinth::chips {

namespace {

#include "core/chips/sid_fir.inc"

constexpr uint32_t kStep       = SidChip::kStep;
constexpr uint32_t kPlaceShift = 28; // дробная часть place_step_

// Вторая ступень: x - от старого к новому, place - строка таблицы и вес
// следующей (15 разрядов).
SOUNDSINTH_HOT_SWAP("sid")
SOUNDSINTH_NOINLINE SOUNDSINTH_NOCLONE int32_t resample(const int16_t* x, uint32_t place) {
    const uint32_t row       = place >> 15;
    constexpr uint32_t kTaps = SidOut::kTaps;
    int32_t ya = 0, yb = 0;
    if (row < kFirPhases / 2u) {
        const int16_t *a = kSidFir[row], *b = kSidFir[row + 1u];
        for (uint32_t i = 0; i < kTaps; i += 4) {
            ya = util::dual_mac(util::dual_mac(ya, a + i, x + i), a + i + 2, x + i + 2);
            yb = util::dual_mac(util::dual_mac(yb, b + i, x + i), b + i + 2, x + i + 2);
        }
    } else {
        // Вторая половина таблицы - первая задом наперёд.
        const int16_t *a = kSidFir[kFirPhases - row], *b = kSidFir[kFirPhases - 1u - row];
        x += kTaps;
        for (uint32_t i = 0; i < kTaps; i += 4) {
            x  -= 4;
            ya  = util::dual_mac_cross(util::dual_mac_cross(ya, a + i, x + 2), a + i + 2, x);
            yb  = util::dual_mac_cross(util::dual_mac_cross(yb, b + i, x + 2), b + i + 2, x);
        }
    }
    const auto w = static_cast<int32_t>(place & 0x7fffu);
    return static_cast<int32_t>((static_cast<int64_t>(ya) * (32768 - w) + static_cast<int64_t>(yb) * w) >> 30);
}

} // namespace

void SidOut::init(uint32_t clock, uint32_t rate, uint32_t sides) {
    new (this) SidOut();
    // Шагов в kBatch отсчётах - меньше места на шине; у C64 - до 1.023 МГц.
    clock_      = std::min(clock, rate * ((SidBus::kSteps - 2u * SidBus::kLate) * kStep) / kBatch);
    rate_       = rate;
    sides_      = sides;
    cycle_step_ = clock_ / rate;
    rem_step_   = clock_ % rate;
    place_step_ = static_cast<uint32_t>((static_cast<uint64_t>(kFirPhases) << (15u + kPlaceShift)) / (kPair * rate));

    const float dt = static_cast<float>(kStep) / static_cast<float>(clock_);
    lp_k_          = 1.0f - std::exp(-dt / (10e3f * 1e-9f));  // 10 кОм, 1 нФ
    hp_k_          = 1.0f - std::exp(-dt / (10e3f * 10e-6f)); // 10 мкФ
}

SOUNDSINTH_ALWAYS_INLINE void SidOut::next() {
    next_cycle_ += cycle_step_;
    next_rem_   += rem_step_;
    if (next_rem_ >= rate_) {
        next_rem_ -= rate_;
        ++next_cycle_;
    }
}

// Шаги шины до такта end - через цепь и первую ступень в историю.
SOUNDSINTH_HOT_SWAP("sid")
SOUNDSINTH_NOINLINE void SidOut::take(uint32_t end) {
    const uint32_t n     = (end - bus_.first) / kStep;
    const uint32_t quiet = std::min(settle_, n);
    if (n == 0) return;
    if (hist_at_ + n / 2u > kHist) {
        for (Side& s : side_) {
            std::copy_n(s.hist + hist_at_ - kTaps, kTaps, s.hist);
        }
        hist_at_ = kTaps;
    }
    for (uint32_t k = 0; k < sides_; ++k) {
        Side& s        = side_[k];
        float* const y = bus_.y[k];
        alignas(4) int16_t x[kHalfTaps - 2 + SidBus::kSteps];
        std::copy_n(s.tail, kHalfTaps - 2, x);
        int16_t* const to = x + kHalfTaps - 2;
        float lp = s.lp, hp = s.hp;
        const float lk = lp_k_, hk = hp_k_;
        // Постоянная составляющая включения не щёлкает.
        for (uint32_t i = 0; i < quiet; ++i) {
            lp    += lk * (y[i] - lp);
            hp     = lp;
            to[i]  = 0;
        }
        for (uint32_t i = quiet; i < n; ++i) {
            lp    += lk * (y[i] - lp);
            hp    += hk * (lp - hp);
            to[i]  = static_cast<int16_t>(util::sat_s16(static_cast<int32_t>(lp - hp)));
        }
        s.lp = lp;
        s.hp = hp;
        std::copy_n(x + n, kHalfTaps - 2, s.tail);
        int16_t* const h = s.hist + hist_at_;
        for (uint32_t i = 0; i < n; i += 2) {
            const int32_t sum = util::dual_mac(util::dual_mac(util::dual_mac(1 << 14, kSidHalf, x + i), kSidHalf + 2, x + i + 2), kSidHalf + 4, x + i + 4);
            h[i / 2u]         = static_cast<int16_t>(util::sat_s16(sum >> 15));
        }
        // Шаги, до которых чипы дошли раньше, - в начало шины.
        std::copy_n(y + n, SidBus::kLate, y);
        std::fill_n(y + SidBus::kLate, n, 0.0f);
    }
    settle_    -= quiet;
    hist_at_   += n / 2u;
    bus_.first  = end;
}

SOUNDSINTH_HOT_SWAP("sid")
void SidOut::render(SidChip* chips, uint32_t count, int32_t* l, int32_t* r, uint32_t n, int32_t gain) {
    while (n != 0) {
        const uint32_t part  = std::min(n, kBatch);
        const uint32_t cycle = next_cycle_, rem = next_rem_;
        for (uint32_t i = 0; i < part; ++i) {
            next();
        }
        const uint32_t end = next_cycle_ & ~(kPair - 1u);
        for (uint32_t i = 0; i < count; ++i) {
            chips[i].run_to(end);
        }
        take(end);
        next_cycle_ = cycle;
        next_rem_   = rem;
        for (uint32_t i = 0; i < part; ++i) {
            next();
            // Место отсчёта после последней целой пары, в долях пары.
            const uint32_t sub   = (next_cycle_ & (kPair - 1u)) * rate_ + next_rem_;
            const auto place     = static_cast<uint32_t>(static_cast<uint64_t>(sub) * place_step_ >> kPlaceShift);
            const uint32_t from  = hist_at_ - (end - (next_cycle_ & ~(kPair - 1u))) / kPair - kTaps;
            const int32_t left   = resample(side_[0].hist + from, place) * gain;
            l[i]                += left;
            r[i]                += sides_ == 1 ? left : resample(side_[1].hist + from, place) * gain;
        }
        l += part;
        r += part;
        n -= part;
    }
}

} // namespace soundsinth::chips
