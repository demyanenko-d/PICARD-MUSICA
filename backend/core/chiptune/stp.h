// SPDX-License-Identifier: MIT
#pragma once

// Sound Tracker Pro, скомпилированный модуль (STP): кадр 1/50 с -> регистры
// AY. Поведение - как у проигрывателя ZXTune (module/players/aym/
// soundtrackerpro.cpp). Паттерн хранится началами ячеек в файле.

#include <cstdint>

#include "core/chiptune/pt3.h"

namespace soundsinth::chiptune {

class Stp {
public:
    static constexpr uint32_t kMaxRows = 64; // разобранных строк паттерна

    // Заголовок и раскладка областей по проверкам ZXTune.
    static bool sniff(const uint8_t* data, uint32_t size);
    // data живёт дольше объекта; зовётся один раз на свежем объекте.
    bool open(const uint8_t* data, uint32_t size);
    void frame(ChipRegs& out);
    uint32_t loops() const { return loops_; }
    // Название из идентификатора; пустая строка - его нет.
    void title(char* out, uint32_t cap) const;

private:
    struct Chan {
        bool enabled = false, envelope = false;
        int32_t volume  = 0;
        int32_t note    = 0;
        uint32_t sample = 0, pos_smp = 0;
        uint32_t orn = 0, pos_orn = 0;
        int32_t slide    = 0;
        int32_t glissade = 0;
    };
    // Сэмпл (строка 4 байта) или орнамент (1 байт): строки, длина, петля.
    struct Object {
        const uint8_t* lines = nullptr;
        uint32_t size = 0, loop = 0;
    };
    struct Rows {
        uint32_t size  = 0;
        uint32_t count = 0;
        uint16_t line[kMaxRows];
        uint16_t cell[kMaxRows][3]; // начало ячейки, 0 - ячейки нет
    };
    struct Cell;

    int32_t scan(uint32_t pattern, Rows& rows, uint32_t* used_samples, uint32_t* used_orns);
    uint32_t decode(uint32_t at, Cell& cell, uint32_t& period, bool& broken) const;
    bool service(uint32_t at, uint32_t bytes);
    bool object(uint32_t table, uint32_t index, uint32_t line_bytes, Object& out);
    void enter(uint32_t pos);
    void new_cell(Chan& c, const Cell& cell);
    void synth(Chan& c, uint32_t index);

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    uint32_t header_     = 10; // заголовок с идентификатором
    uint32_t delta_      = 0;  // поправка адресов Z80 к смещениям
    uint32_t end_        = 0;  // конец задействованных данных
    ServiceRanges ranges_;
    Object samples_[15];
    Object orns_[16];

    uint32_t pos_ = 0, line_ = 0, row_ = 0, quirk_ = 0, loops_ = 0;
    Rows rows_;
    Chan ch_[3];
    ChipRegs regs_;
};

} // namespace soundsinth::chiptune
