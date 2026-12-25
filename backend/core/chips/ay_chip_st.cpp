// SPDX-License-Identifier: MIT
// Холодная часть AY - во флеше: основное ядро AY в SRAM. Один выход (Atari
// ST) нужен только SNDH; заведение чипа, сброс и делитель тактов - раз на
// трек или на запись делителя YM2203.
#include "core/chips/ay_chip.h"

#include <cstring>

namespace soundsinth::chips {

namespace {

// Уровни ЦАП в Q15 (1.0 = 32768) по индексу 0..31: громкость регистра даёт
// vol * 2 + 1, огибающая - свой шаг. Числа - замеры ayumi (Peter Sovietov,
// MIT). У AY соседние пары равны: шагов у него 16.
constexpr uint16_t kDacAy[32] = {0,    0,    328,  328,  474,  474,  690,   690,   1006,  1006,  1493,  1493,  2114,  2114,  3518,  3518,
                                 4148, 4148, 6717, 6717, 9575, 9575, 12217, 12217, 16139, 16139, 20818, 20818, 26397, 26397, 32768, 32768};
constexpr uint16_t kDacYm[32] = {0,    0,    153,  253,  359,  458,  557,  656,  799,   973,   1149,  1324,  1591,  1912,  2230,  2549,
                                 3032, 3640, 4252, 4866, 5789, 6932, 8074, 9211, 10936, 13121, 15315, 17512, 20813, 24838, 28833, 32768};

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

void AyChip::init(uint32_t clock_hz, bool ym, uint32_t rate_hz, bool single) {
    dac_ = ym ? kDacYm : kDacAy;
    // Один канал на уровне 31 - как раздельный: dac_[31].
    st_scale_ = single ? st_scale(dac_[31]) : 0.0f;
    out_.set_clock(clock_hz, 8u * rate_hz);
    now_ = 0;
    reset();
}

void AyChip::reset() {
    std::memset(regs_, 0, sizeof(regs_));
    for (uint32_t c = 0; c < kChannels; ++c) {
        tone_[c]        = 0;
        tone_last_[c]   = now_;
        tone_next_[c]   = now_;
        tone_period_[c] = 1;
        set_tone_period(c);
    }
    lfsr_         = 1;
    noise_period_ = 2u << shift_;
    noise_last_   = now_;
    noise_next_   = now_ + noise_period_;
    env_period_   = 1u << shift_;
    env_shape_    = 0;
    env_segment_  = 0;
    env_value_    = 0;
    env_last_     = now_;
    env_next_     = now_ + env_period_;
    update_activity();
}

void AyChip::set_period_shift(uint32_t shift) {
    catch_up();
    shift_ = static_cast<uint8_t>(shift);
    for (uint32_t c = 0; c < kChannels; ++c) {
        set_tone_period(c);
    }
    set_noise_period();
    set_env_period();
    update_activity();
    emit(now_);
}

} // namespace soundsinth::chips
