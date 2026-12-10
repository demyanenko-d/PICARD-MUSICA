// SPDX-License-Identifier: MIT
#pragma once

// Линейный регистр сдвига на kBits разрядов с шагом kStep: k шагов разом -
// матрица M^k. Столбцы степеней M^(2^i) считает компилятор, прыжок - не
// больше kBits умножений на вектор. Период - 2^kBits - 1.

#include <cstdint>

namespace soundsinth::chips {

template <uint32_t kBits, uint32_t (*kStep)(uint32_t)>
class LfsrJump {
public:
    static constexpr uint32_t kPeriod = (1u << kBits) - 1u;

    constexpr LfsrJump() {
        for (uint32_t j = 0; j < kBits; ++j) {
            col_[0][j] = kStep(1u << j);
        }
        for (uint32_t i = 1; i < kBits; ++i) {
            for (uint32_t j = 0; j < kBits; ++j) {
                col_[i][j] = apply(col_[i - 1], apply(col_[i - 1], 1u << j));
            }
        }
    }

    uint32_t operator()(uint32_t s, uint64_t k) const {
        k %= kPeriod;
        for (uint32_t i = 0; i < kBits; ++i) {
            if ((k >> i) & 1u) s = apply(col_[i], s);
        }
        return s;
    }

private:
    static constexpr uint32_t apply(const uint32_t* col, uint32_t s) {
        uint32_t r = 0;
        for (uint32_t j = 0; j < kBits; ++j) {
            if ((s >> j) & 1u) r ^= col[j];
        }
        return r;
    }

    uint32_t col_[kBits][kBits] = {};
};

} // namespace soundsinth::chips
