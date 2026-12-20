// SPDX-License-Identifier: MIT
#pragma once

// Sound Tracker Pro, скомпилированный модуль (STP): кадр 1/50 с -> регистры
// AY. Поведение - как у проигрывателя ZXTune (module/players/aym/
// soundtrackerpro.cpp). Паттерн хранится началами ячеек в файле.

#include <cstdint>

#include "core/chiptune/ay_tables.h"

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
    void text(bool author, char* out, uint32_t cap) const;
    uint16_t version() const { return bcd_version(1, 0); }

private:
    struct Chan {
        bool enabled        = false;
        bool envelope       = false;
        int32_t attenuation = 0;
        int32_t note        = 0;
        uint32_t sample     = 0;
        uint32_t pos_smp    = 0;
        uint32_t orn        = 0;
        uint32_t pos_orn    = 0;
        int32_t slide       = 0;
        int32_t glissade    = 0;
    };
    // Сэмпл (строка 4 байта) или орнамент (1 байт): строки, длина, петля.
    struct Object {
        const uint8_t* lines = nullptr;
        uint32_t size        = 0;
        uint32_t loop        = 0;
    };
    struct Rows {
        uint32_t size  = 0;
        uint32_t count = 0;
        uint16_t line[kMaxRows];
        uint16_t cell[kMaxRows][3]; // начало ячейки, 0 - ячейки нет
    };
    struct Cell;

    int32_t scan(uint32_t pattern, Rows& rows, ScanUse* use);
    uint32_t decode(uint32_t at, Cell& cell, uint32_t& period, bool& broken) const;
    // Служебная область в ranges (только на время open); учитывается и в
    // конце задействованных данных.
    bool service(ServiceRanges& ranges, uint32_t at, uint32_t bytes);
    bool object(ServiceRanges& ranges, uint32_t table, uint32_t index, uint32_t line_bytes, Object& out);
    void enter(uint32_t pos);
    void new_cell(Chan& c, const Cell& cell);
    void synth(Chan& c, uint32_t index);

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    uint32_t header_     = 10; // заголовок с идентификатором
    uint32_t delta_      = 0;  // поправка адресов Z80 к смещениям
    uint32_t end_        = 0;  // конец задействованных данных
    Object samples_[15];
    Object orns_[16];

    uint32_t pos_   = 0;
    uint32_t line_  = 0;
    uint32_t row_   = 0;
    uint32_t tick_  = 0;
    uint32_t loops_ = 0;
    Rows rows_;
    Chan ch_[3];
    ChipRegs regs_;
};

} // namespace soundsinth::chiptune
