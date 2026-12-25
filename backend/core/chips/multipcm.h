// SPDX-License-Identifier: MIT
#pragma once

// Sega MultiPCM (315-5560, System 32 и Model 1/2): 28 голосов PCM из ПЗУ,
// в начале ПЗУ - таблица сэмплов по 12 байт (начало, петля, длина, LFO,
// огибающая). Огибающая из четырёх участков, LFO высоты и громкости,
// панорама и громкость с плавным подходом, банки Sega по 1 МБ. Поведение -
// как у ядра ElSemi из MAME, которым играет VGMPlay: частота вход / 180.
//
// Порты: 0 - данные в регистр голоса, 1 - выбор голоса, 2 - выбор регистра.
// Регистры голоса: 0 панорама, 1 сэмпл, 2-3 высота, 4 включение, 5
// громкость, 6 LFO и глубина высоты, 7 глубина громкости.

#include <cstdint>

#include "core/chips/pcm_util.h"

namespace soundsinth::chips {

class MultiPcm {
public:
    // read - байт ПЗУ по адресу как есть, masked - по маске степени двух.
    void init(uint32_t clock, RomRead rom, ReadFn masked);
    void write(uint8_t port, uint8_t data);
    // Банк Sega: разряд 0 - левый, 1 - правый, data - номер 64 КБ.
    void bank(uint8_t which, uint16_t data);
    // n отсчётов на частоте чипа, левая и правая стороны.
    void generate(int32_t* l, int32_t* r, uint32_t n);
    uint32_t heard() const;

private:
    struct Sample {
        uint32_t start = 0, loop = 0, end = 0;
        uint8_t ar = 0, dr1 = 0, dr2 = 0, dl = 0, rr = 0, krs = 0, lfovib = 0, am = 0;
    };
    enum State : uint8_t { kAttack, kDecay1, kDecay2, kRelease };
    // Поля по убыванию ширины: без дырок выравнивания на 28 слотах.
    struct Lfo {
        uint32_t step  = 0;
        uint16_t phase = 0;
        uint8_t depth  = 0;
    };
    struct Slot {
        uint8_t regs[8] = {};
        bool playing    = false;
        State state     = kAttack;
        Sample smp;
        uint32_t base = 0, offset = 0, step = 0;
        uint32_t pan = 0, tl = 0, dst_tl = 0;
        int32_t tl_step = 0;
        int32_t prev    = 0;
        int32_t volume  = 0;
        int32_t ar = 0, d1r = 0, d2r = 0, rr = 0, dl = 0;
        Lfo plfo, alfo;
        uint32_t vol_key = 0xffffffffu; // TL и панорама, по которым посчитаны pan_l/pan_r
        int32_t pan_l = 0, pan_r = 0;
    };

    Sample sample(uint32_t id) const;
    // Номер сэмпла слота: регистр 1 и разряд 0 регистра 2.
    static uint32_t sample_id(const Slot& s) { return s.regs[1] + ((s.regs[2] & 1u) << 8); }
    // Октава слота, 4 разряда со знаком в разряде 3.
    static uint32_t octave_bits(const Slot& s) { return ((s.regs[3] >> 4) - 1u) & 0x0fu; }
    void write_slot(Slot& s, uint32_t reg, uint8_t data);
    void eg_calc(Slot& s) const;
    int32_t eg_update(Slot& s) const;
    int32_t slot_sample(Slot& s);
    void lfo_step(Lfo& lfo, uint32_t freq) const;

    Slot slots_[28];
    uint32_t cur_     = 0;
    uint32_t address_ = 0;
    uint32_t bank_    = 0;
    uint32_t bank_l_  = 0;
    uint32_t bank_r_  = 0;
    float rate_       = 0;
    RomRead rom_;
    ReadFn masked_           = nullptr; // то же ПЗУ (rom_.ctx) с маской адреса
    uint32_t ar_step_[64]    = {};
    uint32_t dr_step_[64]    = {};
    int32_t tl_steps_[2]     = {};
    uint16_t lin2exp_[0x400] = {};
    int8_t pscale_[8][256]   = {}; // множитель LFO высоты минус 256
    uint8_t ascale_[8][256]  = {}; // 256 минус множитель LFO громкости
    float tl_gain_[128]      = {};
    float pan_gain_[16][2]   = {};
};

} // namespace soundsinth::chips
