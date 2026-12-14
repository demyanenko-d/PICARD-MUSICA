// SPDX-License-Identifier: MIT
#pragma once

// SQ-Tracker, скомпилированный модуль (SQT): кадр 1/50 с -> регистры AY.
// Поведение - как у проигрывателя ZXTune (module/players/aym/sqtracker.cpp).
//
// Паттерн - поток одного канала, позиция собирает три паттерна со своей
// транспозицией, ослаблением и разрешением эффектов. Поток читается строка
// за строкой прямо в кадре: строки идут по порядку, таблица не нужна.

#include <cstdint>

#include "core/chiptune/ay_tables.h"

namespace soundsinth::chiptune {

class Sqt {
public:
    // Заголовок и раскладка областей по проверкам ZXTune.
    static bool sniff(const uint8_t* data, uint32_t size);
    // data живёт дольше объекта; зовётся один раз на свежем объекте.
    bool open(const uint8_t* data, uint32_t size);
    void frame(ChipRegs& out);
    uint32_t loops() const { return loops_; }

private:
    // Разбор потока паттерна канала.
    struct Stream {
        uint32_t at         = 0;
        uint32_t size       = 0;
        uint32_t counter    = 0;
        uint32_t last_note  = 0;
        uint32_t last_start = 0;
        bool repeat         = false;
    };
    struct Chan {
        uint32_t note         = 0;
        uint32_t attenuation  = 0;
        int32_t transposition = 0;
        const uint8_t* smp    = nullptr; // 98 байт сэмпла, nullptr - канал молчит
        uint32_t smp_tick     = 0;
        uint32_t smp_pos      = 0;
        const uint8_t* orn    = nullptr; // 34 байта орнамента
        uint32_t orn_tick     = 0;
        uint32_t orn_pos      = 0;
        bool envelope         = false;
        int32_t sliding       = 0;
        int32_t glissade      = 0;
        Stream stream;
    };
    struct Cell;

    void line(Stream& s, Cell& cell, bool& broken) const;
    void repeat_params(uint32_t at, Cell& cell, bool& broken) const;
    bool step(Stream& s, Cell& cell, bool& broken) const;
    uint32_t params(uint32_t at, Cell& cell, bool& broken) const;
    bool pattern(uint32_t index, Stream& s, bool& broken) const;
    const uint8_t* object(uint32_t table, uint32_t index, uint32_t bytes, bool& broken);
    void enter(uint32_t pos);
    void new_cell(Chan& c, const Cell& cell);
    void synth(Chan& c, uint32_t index);
    uint8_t byte(uint32_t at, bool& broken) const;

    const uint8_t* data_        = nullptr;
    uint32_t size_              = 0;
    uint32_t delta_             = 0; // адрес компиляции: смещение = адрес - delta_
    uint32_t pos_at_            = 0; // первая позиция, по 7 байт
    uint32_t positions_         = 0;
    uint32_t loop_pos_          = 0;
    uint32_t end_               = 0; // конец задействованных данных
    const uint8_t* samples_[27] = {};
    const uint8_t* orns_[27]    = {};

    uint32_t pos_       = 0;
    uint32_t line_      = 0;
    uint32_t tick_      = 0;
    uint32_t tempo_     = 32;
    uint32_t loops_     = 0;
    uint32_t pat_tempo_ = 0; // темп позиции с эффектами её строк, 0 - 32
    Chan ch_[3];
    ChipRegs regs_;
};

} // namespace soundsinth::chiptune
