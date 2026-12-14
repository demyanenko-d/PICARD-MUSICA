// SPDX-License-Identifier: MIT
// Один выход AY (Atari ST) - во флеше: основное ядро AY в SRAM, а этот режим
// нужен только SNDH.
#include "core/chips/ay_chip.h"

namespace soundsinth::chips {

namespace {

// Проводимости уровней 0..31 одного выхода, от уровня 31 вниз; уровень 0 - почти ноль.
struct StConductance {
    float g[32] = {};
    constexpr StConductance() {
        constexpr double kWarp = 5.0 / 3.0, kStep = 1.19;
        double cc = 2.0 / 3.0 / (1.0 - 1.0 / kWarp) - 2.0 / 3.0;
        for (int32_t i = 31; i >= 1; --i) {
            g[i] = static_cast<float>(cc / 2.0);
            cc   = 1.0 / (1.0 - 1.0 / kStep / (1.0 / cc + 1.0)) - 1.0;
        }
        g[0] = 1e-8f;
    }
};
constexpr StConductance kStG{};

} // namespace

float AyChip::st_scale(uint16_t full) {
    return static_cast<float>(full) * (1.0f + kStG.g[31]) / kStG.g[31];
}

// Один выход (Atari ST): каналы подтянуты к общему 1 кОм, напряжение s / (1 + s),
// s - сумма проводимостей в долях 1 кОм. Модель проводимости - по замерам Savinkoff,
// Simoes, Gerard: шаг 2^(1/4) с поправкой на делитель, kWarp - отношение полной шкалы.
int32_t AyChip::st_level() const {
    float s = 0;
    for (uint32_t c = 0; c < kChannels; ++c) {
        s += kStG.g[amp(c)] * static_cast<float>(gate(c)) * 0.5f;
    }
    return static_cast<int32_t>(st_scale_ * s / (1.0f + s));
}

} // namespace soundsinth::chips
