// SPDX-License-Identifier: MIT
#pragma once

// Pro Tracker 2.x: кадр 1/50 с -> регистры AY. Поведение - как у
// проигрывателя ZXTune (module/players/aym/protracker2.cpp). Паттерн
// хранится началами ячеек в файле; строка разбирается в свой кадр.

#include <cstdint>

#include "core/chiptune/ay_tables.h"

namespace soundsinth::chiptune {

class Pt2 {
public:
    static constexpr uint32_t kMaxSize = 0x3800; // дальше ZXTune не смотрит
    // Строк паттерна: 64 и пропуск до 63 строк за последней.
    static constexpr uint32_t kMaxRows = 128;

    // Заголовок и список позиций по проверкам ZXTune, без разбора паттернов.
    static bool sniff(const uint8_t* data, uint32_t size);
    // data живёт дольше объекта; зовётся один раз на свежем объекте. false -
    // не PT2 или модуль битый (ни одного паттерна от 5 строк, ни одного
    // сэмпла, поток канала вне данных).
    bool open(const uint8_t* data, uint32_t size);
    void frame(ChipRegs& out);
    uint32_t loops() const { return loops_; }
    // Название без пробелов по краям; пустая строка - поле пустое.
    void text(bool author, char* out, uint32_t cap) const;
    uint16_t version() const { return bcd_version(2, 0); }

private:
    struct Chan {
        bool enabled     = false;
        bool envelope    = false;
        int32_t note     = 0;
        int32_t prev     = 0; // нота периода; до конца глиссандо к ноте - прежняя
        uint32_t sample  = 1;
        uint32_t pos_smp = 0;
        uint32_t orn     = 0;
        uint32_t pos_orn = 0;
        uint32_t volume  = 15;
        int32_t noise    = 0;
        int32_t sliding  = 0;
        int32_t gliss    = 0;
        int32_t target   = -1; // нота цели глиссандо, -1 - нет
    };
    struct Rows {
        uint32_t size = 0;
        uint16_t cell[kMaxRows][3]; // начало ячейки в файле, 0 - ячейки нет
        uint8_t tempo[kMaxRows];    // 0 - не задана
    };
    // Сэмпл (строка 3 байта) или орнамент (1 байт): строки, длина, петля и
    // сколько строк есть в файле; за ними - строки по умолчанию.
    struct Object {
        const uint8_t* lines = nullptr;
        uint32_t size        = 0;
        uint32_t loop        = 0;
        uint32_t parsed      = 0;
    };
    struct Cell;
    // Пропуск строк каналов: при смене позиции плееры Z80 меняют только
    // указатели, счётчики и периоды переходят в следующий паттерн.
    struct Skip {
        uint32_t counter[3] = {};
        uint32_t period[3]  = {};
    };

    // skip - состояние на входе в паттерн и на выходе; nullptr - с нуля.
    int32_t scan(uint32_t pattern, Rows& rows, ScanUse* use, Skip* skip = nullptr) const;
    uint32_t decode(uint32_t at, Cell& cell, uint32_t& period) const;
    Object object(uint32_t offset, uint32_t line_bytes) const;
    void enter(uint32_t pos);
    void new_cell(Chan& c, const Cell& cell);
    void synth(Chan& c, uint32_t index);
    uint8_t byte(uint32_t at) const { return at < size_ ? data_[at] : 0u; }

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    uint32_t positions_  = 0;
    uint32_t pat_off_    = 0;
    uint32_t min_cell_   = 0;
    Object samples_[32];
    Object orns_[16];

    uint32_t pos_   = 0;
    uint32_t line_  = 0;
    uint32_t tick_  = 0;
    uint32_t tempo_ = 2;
    uint32_t loops_ = 0;
    Skip skip_;
    Rows rows_;
    Chan ch_[3];
    ChipRegs regs_;
};

} // namespace soundsinth::chiptune
