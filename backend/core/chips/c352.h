// SPDX-License-Identifier: MIT
#pragma once

// Namco C352: 32 голоса PCM из ПЗУ, 8 разрядов или mu-law, шум, петли
// вперёд, назад и туда-обратно, четыре громкости (перед и зад каждой
// стороны) с плавным подходом к заданной. Поведение - как у ядра superctr
// 2.0, которым играет VGMPlay: частота вход / делитель, линейная
// интерполяция внутри голоса, сумма в 32 разрядах.
//
// Регистры - 16-разрядные слова: 0x000-0x0FF - по 8 на голос (громкость
// перед, громкость зад, частота, флаги, банк, начало, конец, петля), 0x200 -
// управление, 0x202 - включение и снятие голосов по флагам.

#include <cstdint>

namespace soundsinth::chips {

class C352 {
public:
    using ReadFn = uint8_t (*)(void* ctx, uint32_t addr);

    // mute_rear - выходы зада не слышны (разряд 31 частоты в VGM).
    void init(bool mute_rear, ReadFn read, void* ctx);
    void write(uint32_t reg, uint16_t data);
    // n отсчётов на частоте чипа, левая и правая стороны.
    void generate(int32_t* l, int32_t* r, uint32_t n);
    uint32_t heard() const;

private:
    struct Voice {
        uint32_t pos = 0, counter = 0;
        int16_t sample = 0, last = 0;
        uint16_t vol_f = 0, vol_r = 0, freq = 0, flags = 0;
        uint16_t bank = 0, start = 0, end = 0, loop = 0;
        uint16_t cur[4] = {};
    };
    void fetch(Voice& v);

    Voice v_[32];
    uint16_t random_  = 0x1234;
    uint16_t control_ = 0;
    bool mute_rear_   = false;
    ReadFn read_      = nullptr;
    void* ctx_        = nullptr;
};

} // namespace soundsinth::chips
