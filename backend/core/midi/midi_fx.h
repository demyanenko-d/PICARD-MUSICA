// SPDX-License-Identifier: MIT
#pragma once

// Блоки эффектов Yamaha XG (Variation, Insertion 1..4) и задержка Roland GS:
// что прислал SysEx и во что это сворачивается у нас - посылы канала в
// общие ревербератор, хорус и эхо. Играются реверберация, хорус и эхо;
// остальные типы эффектов на посылы не влияют.

#include <cstdint>

#include "core/midi/midi_sysex.h"
#include "core/model/delay_config.h"

namespace soundsinth::midi {

// Посылы канала MIDI, 0..127; delay_block - чьими параметрами звучит эхо.
struct FxSends {
    uint8_t reverb      = 0;
    uint8_t chorus      = 0;
    uint8_t delay       = 0;
    uint8_t delay_block = 0;
};

class EffectBlocks {
public:
    EffectBlocks() { reset(ResetKind::None); }

    // Умолчания XG и GS. Задержка GS слушает CC94 только после сброса GS.
    void reset(ResetKind mode);
    // Событие kEffectBlockStatus: id - блок и поле (fx_id).
    void set(uint8_t id, uint8_t value);

    // CC91, CC93 и CC94 канала ch вместе с блоками.
    FxSends sends(uint8_t ch, uint8_t cc91, uint8_t cc93, uint8_t cc94) const;
    // Эхо блока block; beat - четверть в 0.1 мс, для задержек в долях такта.
    model::DelayConfig delay(uint8_t block, uint32_t beat) const;

private:
    static constexpr uint32_t kParams = 10;
    struct Block {
        uint8_t type;
        uint8_t type_lsb;
        uint16_t p[kParams];
        uint8_t level; // возврат, у Variation на посылах
        uint8_t reverb;
        bool system; // подключение: посылом CC94 или в разрыв партии part
        uint8_t part;
    };

    static uint32_t return_of(const Block& b) { return b.system ? b.level : 64u; }
    static void load_defaults(Block& b);
    static void add(const Block& b, uint8_t index, uint32_t level, FxSends& out);
    model::DelayConfig gs_delay() const;

    Block blocks_[kFxGsDelay]; // Variation и Insertion 1..4
    uint8_t gs_[kFxGsParams];
    bool gs_mode_;
};

} // namespace soundsinth::midi
