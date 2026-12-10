// SPDX-License-Identifier: MIT
#pragma once

// Pro Sound Creator 1.00-1.07 (PSC): кадр 1/50 с -> регистры AY. Поведение -
// как у проигрывателя ZXTune (module/players/aym/prosoundcreator.cpp).
// Каждая позиция задаёт свой паттерн (длина и три потока); паттерн
// хранится началами ячеек в файле.

#include <cstdint>

#include "core/chiptune/pt3.h"

namespace soundsinth::chiptune {

class Psc {
public:
    static constexpr uint32_t kMaxSize = 0x4200; // дальше ZXTune не смотрит
    static constexpr uint32_t kMaxRows = 255;    // длина паттерна - байт

    // Заголовок и области по проверкам ZXTune, без разбора паттернов.
    static bool sniff(const uint8_t* data, uint32_t size);
    // data живёт дольше объекта; зовётся один раз на свежем объекте. false -
    // не PSC или модуль битый.
    bool open(const uint8_t* data, uint32_t size);
    void frame(ChipRegs& out);
    uint32_t loops() const { return loops_; }
    // Название и автор из идентификатора "PSC V"; пусто - его нет.
    void text(bool author, char* out, uint32_t cap) const;
    // Версия редактора из идентификатора ("PSC V1.07" - 107), 0 - нет.
    uint32_t version() const;

private:
    // Сэмпл (строка 6 байт) или орнамент (2 байта): строки до флага конца,
    // не больше 32.
    struct Object {
        const uint8_t* lines = nullptr;
        uint32_t size        = 0;
    };
    // Итератор сэмпла или орнамента: позиция, петля,
    // выход из петли.
    struct Iter {
        const Object* obj = nullptr;
        uint32_t pos      = 0;
        uint32_t loop     = 0;
        bool brk          = false;
    };
    struct Chan {
        Iter smp;
        Iter orn;
        int32_t note        = 0;
        int16_t tone_acc    = 0;
        int32_t sliding     = 0;
        int32_t glissade    = 0;
        uint32_t steps      = 0;
        uint32_t vs_counter = 0;
        uint32_t vs_period  = 0;
        int32_t vs_delta    = 0;
        uint32_t volume     = 0;
        int32_t attenuation = 0;
        uint32_t noise_acc  = 0;
        bool env_enabled    = false;
    };
    struct Rows {
        uint32_t size = 0;
        uint16_t cell[kMaxRows][3]; // начало ячейки в файле, 0 - ячейки нет
        uint8_t tempo[kMaxRows];    // 0 - не задан
    };
    struct Cell;

    bool scan(uint32_t record, Rows& rows, uint32_t* used_samples, uint32_t* used_orns, uint32_t* end) const;
    uint32_t decode(uint32_t chan, uint32_t at, Cell& cell, uint32_t& period, bool& broken) const;
    bool object(uint32_t addr, uint32_t line_bytes, Object& o, uint32_t& end) const;
    void enter(uint32_t pos);
    void new_cell(Chan& c, const Cell& cell);
    void synth(Chan& c, uint32_t index);
    static void next(Iter& it, uint32_t line_bytes, uint32_t flags_at);

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    uint32_t pos_off_    = 0;
    uint32_t positions_  = 0;
    uint32_t loop_       = 0;
    Object samples_[32];
    Object orns_[32];

    uint32_t pos_        = 0;
    uint32_t line_       = 0;
    uint32_t quirk_      = 0;
    uint32_t tempo_      = 3;
    uint32_t loop_temp_  = 0; // скорость на первом входе в позицию петли
    uint32_t loops_      = 0;
    uint32_t env_tone_   = 0;
    uint32_t noise_base_ = 0;
    Rows rows_;
    Chan ch_[3];
    ChipRegs regs_;
};

} // namespace soundsinth::chiptune
