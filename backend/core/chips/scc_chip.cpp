// SPDX-License-Identifier: MIT
#include "core/chips/scc_chip.h"

#include <new>

namespace soundsinth::chips {

namespace {

constexpr uint32_t kWaveStep = 1u << 27; // фаза на отсчёт волны
constexpr int32_t kFracBits  = 3;        // дробные разряды уровня в строке разностей

} // namespace

void SccChip::init(uint32_t clock, uint32_t rate) {
    new (this) SccChip();
    // Шагов волны в секунду - вход / 16 * 32 / (период + 1).
    scale_ = static_cast<uint64_t>(clock) * 2u * kWaveStep / rate;
}

void SccChip::write(uint32_t port, uint8_t reg, uint8_t data) {
    switch (port) {
        case 0:
            if ((test_ & 0x40u) != 0 || ((test_ & 0x80u) != 0 && reg >= 0x60) || reg >= 0x80) return;
            v_[reg >> 5].wave[reg & 0x1fu] = static_cast<int8_t>(data);
            if (reg >= 0x60) v_[4].wave[reg & 0x1fu] = static_cast<int8_t>(data);
            break;
        case 1: {
            if (reg >= 2u * kChannels) return;
            Voice& v = v_[reg >> 1];
            // Запись периода обнуляет дробь места в волне; разряд 5 проверки -
            // место перед началом волны.
            if ((test_ & 0x20u) != 0) v.phase = ~0u;
            v.phase  &= ~(kWaveStep - 1u);
            v.period  = static_cast<uint16_t>((reg & 1u) != 0 ? (v.period & 0x0ffu) | ((data & 0x0fu) << 8) : (v.period & 0xf00u) | data);
            // Период меньше 9: чтение волны стоит, выход держит текущий отсчёт.
            v.delta = v.period < 9 ? 0u : static_cast<uint32_t>(scale_ / (v.period + 1u));
            break;
        }
        case 2:
            if ((reg & 7u) < kChannels) v_[reg & 7u].volume = data & 0x0fu;
            break;
        case 3:
            for (uint32_t c = 0; c < kChannels; c++) {
                v_[c].key = ((data >> c) & 1u) != 0;
            }
            break;
        case 4:
            if ((test_ & 0x40u) == 0 && reg < 32u * kChannels) v_[reg >> 5].wave[reg & 0x1fu] = static_cast<int8_t>(data);
            break;
        case 5:
            test_ = data;
            break;
        default:
            break;
    }
}

// Отсчёт канала - (волна * громкость) без 4 младших разрядов, как у железа
// (замер Jon De Schrijder, openMSX SCC.cc; MAME, Furnace).
void SccChip::put(Voice& v, uint32_t idx, uint32_t phase) {
    const int32_t vol = v.key ? v.volume : 0;
    const int32_t y   = ((v.wave[v.phase >> 27] * vol) & ~15) * (1 << kFracBits);
    out_.step(0, idx, phase, y - v.last);
    v.last = y;
}

void SccChip::render(Row* row, int32_t* l, int32_t* r, int32_t gain, uint32_t n) {
    out_.begin(n, row);
    for (Voice& v : v_) {
        put(v, 0, 0); // записи перед этим куском
        const uint32_t end = v.phase + v.delta * n;
        // Молчащий канал идёт по волне дальше.
        if (v.key && v.volume != 0) {
            wave_steps(kWaveStep - (v.phase & (kWaveStep - 1u)), kWaveStep, v.delta, n, [&](uint32_t idx, uint32_t phase) {
                v.phase = (v.phase & ~(kWaveStep - 1u)) + kWaveStep;
                put(v, idx, phase);
            });
        }
        v.phase = end;
    }
    out_.end([&](uint32_t i, const int32_t* v) {
        const int32_t s  = (v[0] * gain) >> kFracBits;
        l[i]            += s;
        r[i]            += s;
    });
}

} // namespace soundsinth::chips
