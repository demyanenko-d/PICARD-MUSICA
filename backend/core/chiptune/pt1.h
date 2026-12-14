// SPDX-License-Identifier: MIT
#pragma once

// Pro Tracker 1.x: кадр 1/50 с -> регистры AY. Поведение - как у
// проигрывателя ZXTune (module/players/aym/protracker1.cpp). Паттерн
// хранится началами ячеек в файле; строка разбирается в свой кадр.

#include <cstdint>

#include "core/chiptune/ay_tables.h"

namespace soundsinth::chiptune {

class Pt1 {
public:
    static constexpr uint32_t kMaxSize = 0x2800; // дальше ZXTune не смотрит
    // Строк паттерна: 64 и пропуск до 78 строк за последней.
    static constexpr uint32_t kMaxRows = 64 + 79;

    // Заголовок и список позиций по проверкам ZXTune, без разбора паттернов.
    static bool sniff(const uint8_t* data, uint32_t size);
    // data живёт дольше объекта; зовётся один раз на свежем объекте. false -
    // не PT1 или модуль битый (ни одного паттерна от 5 строк, ни одного
    // сэмпла в данных, поток канала вне данных, модуль короче 256 байт).
    bool open(const uint8_t* data, uint32_t size);
    void frame(ChipRegs& out);
    uint32_t loops() const { return loops_; }
    // Название без пробелов по краям; пустая строка - поле пустое.
    void text(bool author, char* out, uint32_t cap) const;
    uint16_t version() const { return bcd_version(1, 0); }

private:
    struct Chan {
        bool enabled         = false;
        bool envelope        = false;
        int32_t note         = 0;
        uint32_t sample      = 0;
        uint32_t smp_orn_pos = 0; // строка сэмпла, ей же индексируется орнамент
        uint32_t orn         = 0;
        uint32_t volume      = 15;
    };
    struct Rows {
        uint32_t size = 0;
        uint16_t cell[kMaxRows][3]; // начало ячейки в файле, 0 - ячейки нет
        uint8_t tempo[kMaxRows];    // 0 - не задана
    };
    // Сэмпл (строка 3 байта) или орнамент (1 байт): строки, длина, петля и
    // сколько строк прочитано из файла; дальше - строки по умолчанию.
    struct Object {
        const uint8_t* lines = nullptr;
        uint32_t size        = 0;
        uint32_t loop        = 0;
        uint32_t parsed      = 0;
    };
    struct Cell;

    int32_t scan(uint32_t pattern, Rows& rows, ScanUse* use) const;
    bool sample(uint32_t offset, Object& o, uint32_t& end) const;
    void orn(uint32_t offset, Object& o, uint32_t& end) const;
    uint32_t decode(uint32_t at, Cell& cell, uint32_t& period) const;
    // Байт данных; аргумент за концом данных - ноль.
    uint8_t byte(uint32_t at) const { return at < size_ ? data_[at] : 0u; }
    void enter(uint32_t pos);
    void new_cell(Chan& c, const Cell& cell);
    void synth(Chan& c, uint32_t index);

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    uint32_t positions_  = 0;
    uint32_t pat_off_    = 0;
    uint32_t min_cell_   = 0;
    Object samples_[16];
    Object orns_[16];

    uint32_t pos_        = 0;
    uint32_t line_       = 0;
    uint32_t tick_       = 0;
    uint32_t tempo_      = 2;
    uint32_t loop_tempo_ = 0; // скорость на первом входе в позицию петли
    uint32_t loops_      = 0;
    Rows rows_;
    Chan ch_[3];
    ChipRegs regs_;
};

} // namespace soundsinth::chiptune
