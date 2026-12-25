// SPDX-License-Identifier: MIT
#pragma once

// Konami SCC (K051649) и SCC+ (K052539): пять каналов, у каждого волна из 32
// отсчётов со знаком, период 12 разрядов и громкость 4 разряда. Тон канала -
// вход / (16 * (период + 1)), канал с периодом меньше 9 стоит. Выход - на
// частоте выхода, шаги волны - ступеньками BLEP.
//
// Регистры - шесть портов:
//   0 - волны SCC: четыре по 32 байта, канал 5 играет волну канала 4;
//   1 - периоды: младший и старший байт на канал;
//   2 - громкости; 3 - включение каналов, разряд на канал;
//   4 - волны SCC+: пять по 32 байта;
//   5 - проверка: разряд 6 запрещает запись волн, разряд 7 - волн каналов
//       4 и 5 через порт 0, разряд 5 - запись периода сбрасывает счётчик.

#include <cstdint>

#include "core/chips/blep.h"

namespace soundsinth::chips {

class SccChip {
public:
    static constexpr uint32_t kChannels = 5;
    static constexpr uint32_t kMaxBatch = 64;
    using Row                           = BlepMix<1, kMaxBatch>::Row;

    void init(uint32_t clock, uint32_t rate);
    void write(uint32_t port, uint8_t reg, uint8_t data);
    // n отсчётов суммы каналов с усилением gain добавляются к l и r; отсчёт
    // канала - волна на громкость, до 128 * 15. row - строка разностей на
    // время вызова.
    void render(Row* row, int32_t* l, int32_t* r, int32_t gain, uint32_t n);
    // Каналов с ключом и громкостью не ноль, для телеметрии.
    uint32_t heard() const {
        uint32_t n = 0;
        for (const Voice& v : v_) {
            n += v.key && v.volume != 0 ? 1u : 0u;
        }
        return n;
    }

private:
    struct Voice {
        uint32_t phase  = 0; // место в волне - старшие 5 разрядов
        uint32_t delta  = 0; // рост за отсчёт выхода; 0 - волна стоит
        int32_t last    = 0; // уровень в строке разностей
        uint16_t period = 0;
        uint8_t volume  = 0;
        bool key        = false;
        int8_t wave[32] = {};
    };
    void put(Voice& v, uint32_t idx, uint32_t phase);
    Voice v_[kChannels];
    uint8_t test_   = 0;
    uint64_t scale_ = 0; // рост фазы за отсчёт выхода при периоде + 1 = 1
    BlepMix<1, kMaxBatch> out_;
};

} // namespace soundsinth::chips
