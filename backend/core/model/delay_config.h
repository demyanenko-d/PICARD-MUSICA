// SPDX-License-Identifier: MIT
#pragma once

// Параметры эха .mid: что посчитал разбор SysEx и что играет линия движка.

#include <cstdint>
#include <cstring>

namespace soundsinth::model {

// Линия - степень двойки: позиция заворачивается маской. 65536 отсчётов -
// 1486 мс при 44100 Гц, самая длинная задержка XG.
inline constexpr uint32_t kDelayLineLen = 65536;

// Задержки - в отсчётах, 1..kDelayLineLen - 1. Уровни отводов - Q14 вместе с
// возвратом эффекта. Одни 16-битные поля: сверяется побайтно.
struct DelayConfig {
    uint16_t left        = 1;
    uint16_t right       = 1;
    uint16_t center      = 1;
    uint16_t loop        = 1; // отвод обратной связи
    int16_t left_q14     = 0;
    int16_t right_q14    = 0;
    int16_t center_q14   = 0;    // в обе стороны
    int16_t feedback_q15 = 0;    // со знаком
    uint16_t damp_q12    = 4096; // верх в обратной связи; 4096 - не срезан
    uint16_t reverb_q14  = 0;    // эхо - ещё и в ревербератор

    bool operator==(const DelayConfig& o) const { return std::memcmp(this, &o, sizeof(*this)) == 0; }
    bool operator!=(const DelayConfig& o) const { return !(*this == o); }
};
static_assert(sizeof(DelayConfig) == 20, "no padding: the config is compared as bytes");

} // namespace soundsinth::model
