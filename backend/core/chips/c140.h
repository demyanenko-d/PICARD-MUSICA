// SPDX-License-Identifier: MIT
#pragma once

// Namco C140 (и ASIC 219): 24 голоса (у 219 - 16) PCM из ПЗУ, 8 разрядов
// или сжатые 13, петля, громкость сторон. Поведение - как у ядра MAME,
// которым играет VGMPlay: частота вход / 384 (clock меньше 1 МГц - уже
// частота отсчётов), линейная интерполяция внутри голоса, сумма голосов в
// 16 разрядах с переполнением.
//
// Регистры 0x000-0x1FF: 16 байт на голос (громкости, частота, банк, режим,
// начало, конец, петля); банки 219 - 0x1F1-0x1F7.

#include <cstdint>

#include "core/chips/pcm_util.h"

namespace soundsinth::chips {

class C140 {
public:
    // Вид чипа (type в init): Namco System 2, System 21, ASIC 219.
    static constexpr uint8_t kSystem2  = 0;
    static constexpr uint8_t kSystem21 = 1;
    static constexpr uint8_t kAsic219  = 2;

    // type - банки: 0 System 2, 1 System 21, 2 ASIC 219 (байт 0x96
    // заголовка VGM).
    void init(uint32_t clock, uint8_t type, ReadFn read, void* ctx);
    void write(uint32_t reg, uint8_t data);
    void next(int32_t& l, int32_t& r);
    uint32_t rate() const { return rate_; }
    uint32_t heard() const;

private:
    struct Voice {
        int32_t offset = 0, pos = 0;
        bool key     = false;
        int32_t last = 0, prev = 0, delta = 0;
        int32_t bank = 0, mode = 0, start = 0, end = 0, loop = 0;
    };
    int8_t sample(uint32_t voice, int32_t start, int32_t bank, int32_t pos) const;

    uint8_t regs_[0x200]                = {};
    static constexpr uint32_t kChannels = 24;
    Voice v_[kChannels];
    uint32_t rate_ = 0;
    float pbase_   = 0;
    uint8_t type_  = 0;
    ReadFn read_   = nullptr;
    void* ctx_     = nullptr;
};

} // namespace soundsinth::chips
