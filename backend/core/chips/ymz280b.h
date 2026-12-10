// SPDX-License-Identifier: MIT
#pragma once

// Yamaha YMZ280B (PCMD8): 8 голосов, ADPCM Yamaha 4 разряда, PCM 8 и 16
// разрядов из ПЗУ до 16 МБ, петля, громкость и панорама. Поведение - как у
// ядра MAME 0.143, которым играет VGMPlay: счёт на частоте вход / 192,
// каждый голос сам ведёт свою частоту отсчётов линейной интерполяцией;
// после конца сэмпла - спад к нулю по 15/16 на отсчёт.
//
// Регистры: 0x00-0x7F - голоса (высота, режим и включение, громкость,
// панорама, адреса начала, петли, конца по три байта), 0xFF - разрешение
// включения.

#include <cstdint>

namespace soundsinth::chips {

class Ymz280b {
public:
    using ReadFn = uint8_t (*)(void* ctx, uint32_t addr);

    void init(uint32_t clock, ReadFn read, void* ctx);
    void write(uint8_t reg, uint8_t data);
    // n отсчётов на частоте вход / 192, левая и правая стороны.
    void generate(int32_t* l, int32_t* r, uint32_t n);
    uint32_t heard() const;

private:
    struct Voice {
        bool playing = false, keyon = false, looping = false;
        bool fading  = false; // после конца сэмпла: спад к нулю
        uint8_t mode = 0, level = 0, pan = 0;
        uint16_t fnum  = 0;
        uint32_t start = 0, stop = 0, loop_start = 0, loop_end = 0, position = 0;
        int32_t signal = 0, step = 0, loop_signal = 0, loop_step = 0;
        uint32_t loop_count = 0;
        int32_t out_l = 0, out_r = 0;
        uint32_t out_step = 0, out_pos = 1u << 14;
        int16_t last = 0, curr = 0;
    };
    int16_t next(Voice& v);
    void set_step(Voice& v) const;
    static void set_volumes(Voice& v);

    Voice v_[8];
    uint8_t reg_   = 0;
    bool keyon_en_ = false;
    double master_ = 0, rate_ = 0;
    ReadFn read_ = nullptr;
    void* ctx_   = nullptr;
};

} // namespace soundsinth::chips
