// SPDX-License-Identifier: MIT
#pragma once

// Atari POKEY ближе к чипу, для SAP (эталон - ASAP): четыре канала с
// делителями:
// - полиномы 4/5/9/17 идут по абсолютному такту, у канала - со сдвигом на
//   его номер;
// - канал с громкостью 0 не считается, но фаза его счётчика идёт: громкость
//   вернулась - фаза та же, что без остановки;
// - "только громкость" (AUDC разряд 4) - постоянный уровень на полную
//   громкость;
// - фильтр: тик канала 3 (4) защёлкивает выход канала 1 (2), выход канала -
//   его выход XOR защёлка;
// - SKCTL с нулём в разрядах 0-1 (сброс) - полиномы стоят, считают только
//   каналы на 1.79 МГц (чистый тон без poly5 звучит); при выходе из сброса
//   полиномы с начала, остальные каналы - тик сразу; STIMER - счётчики заново;
// - выход - сумма громкостей через сжатие ЦАП (kDac, по замеру чипов AMI);
//   полоса и постоянная составляющая - у вызывающего.
// Интерфейс: события start/advance, ступенчатый level.

#include <cstdint>

#include "core/chips/pokey_regs.h"

namespace soundsinth::chips {

class PokeyHw {
public:
    static void fill_p17(uint8_t* bits); // kPokeyP17Bytes байт
    // p17 - таблица fill_p17, живёт дольше чипа.
    void init(const uint8_t* p17);
    // Регистры 0x00-0x08 (AUDF/AUDC 1-4, AUDCTL), 0x09 STIMER, 0x0F SKCTL.
    void write(uint8_t reg, uint8_t data);
    uint32_t start();
    void advance(uint32_t ticks);
    int32_t level() const { return level_ + speaker_; }
    uint32_t heard() const;

private:
    static constexpr uint32_t kChannels = kPokeyChannels;

    void tick(uint32_t ch);
    void restart(uint32_t ch);
    void reperiod();
    void relevel();
    bool counts(uint32_t ch) const;
    bool fast(uint32_t ch) const;

    int32_t counter_[kChannels]  = {};
    uint32_t period_[kChannels]  = {kClocks64kHz, kClocks64kHz, kClocks64kHz, kClocks64kHz};
    uint32_t stopped_[kChannels] = {}; // такт остановки (громкость 0) и счёт на нём
    int32_t rest_[kChannels]     = {};
    bool running_[kChannels]     = {};
    uint8_t out_[kChannels]      = {};
    uint8_t latch_[2]            = {}; // фильтры каналов 1 и 2
    uint8_t audf_[kChannels]     = {};
    uint8_t audc_[kChannels]     = {};
    uint8_t audctl_              = 0;
    bool reset_                  = false; // SKCTL: сброс
    uint8_t skctl_               = 3;     // SKCTL целиком: разряд 3 - двухтональный режим
    uint32_t now_                = 0;     // такт от начала (по модулю 2^32)
    // Шаг полиномов; poly9 - не с нуля: общий счёт ASAP 15 * 31 * 131071
    // по модулю 511 (у чипа начальная фаза случайна).
    uint32_t p4_             = 0;
    uint32_t p5_             = 0;
    uint32_t p9_             = 23;
    uint32_t p17_            = 0;
    int32_t level_           = 0;
    int32_t speaker_         = 0; // динамик GTIA (SAP): запись регистра 10, разряд 3 в нуле - ступенька
    const uint8_t* p17_bits_ = nullptr;
};

} // namespace soundsinth::chips
