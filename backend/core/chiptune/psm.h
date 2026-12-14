// SPDX-License-Identifier: MIT
#pragma once

// Pro Sound Maker, компилированный модуль (PSM): кадр 1/50 с -> регистры AY.
// Поведение - как у проигрывателя ZXTune (module/players/aym/
// prosoundmaker.cpp). Паттерн хранится началами ячеек в файле; нота в
// потоке задана разностью с прежней, поэтому вместе с ячейкой хранится и
// нота.

#include <cstdint>

#include "core/chiptune/ay_tables.h"

namespace soundsinth::chiptune {

class Psm {
public:
    static constexpr uint32_t kMaxSize = 0x4000; // дальше ZXTune не смотрит
    // Строк паттерна: 64 и пропуск до 64 строк за последней.
    static constexpr uint32_t kMaxRows = 64 + 65;

    // Заголовок и области по проверкам ZXTune, без разбора паттернов.
    static bool sniff(const uint8_t* data, uint32_t size);
    // data живёт дольше объекта; зовётся один раз на свежем объекте. false -
    // не PSM или модуль битый.
    bool open(const uint8_t* data, uint32_t size);
    void frame(ChipRegs& out);
    uint32_t loops() const { return loops_; }
    // Название из промежутка за заголовком (после "psm1\0"); пусто - нет.
    void text(bool author, char* out, uint32_t cap) const;
    uint16_t version() const { return bcd_version(1, 0); }

private:
    // Сэмпл (строка 3 байта) или орнамент (1 байт): строки, длина, петля,
    // сколько строк прочитано из файла; у сэмпла - изменение громкости на
    // петле и его период в проходах.
    struct Object {
        const uint8_t* lines = nullptr;
        uint32_t size        = 0;
        uint32_t loop        = 0;
        uint32_t parsed      = 0;
        uint32_t vd_period   = 0;
        int32_t vd_value     = 0;
    };
    struct Chan {
        bool enabled           = false;
        int32_t note           = 0;
        const Object* smp      = nullptr;
        uint32_t smp_pos       = 0;
        uint32_t smp_loops     = 0;
        bool smp_finished      = false;
        const Object* orn      = nullptr;
        uint32_t orn_pos       = 0;
        bool orn_finished      = false;
        bool orn_keep          = false;
        bool env_reinit        = false;
        uint32_t env_type      = 0;
        int32_t env_note       = -1; // огибающая от ноты; -1 - нет
        int32_t env_tone       = -1; // огибающая с периодом; -1 - нет
        int32_t volume_delta   = 0;
        int32_t base_vol_delta = 0;
        int32_t slide          = 0;
    };
    struct Rows {
        uint32_t size = 0;
        uint16_t cell[kMaxRows][3]; // начало ячейки в файле, 0 - ячейки нет
        uint8_t note[kMaxRows][3];  // нота канала до ячейки
    };
    struct Cell;

    int32_t scan(uint32_t pattern, Rows& rows, ScanUse* use) const;
    Object sample(uint32_t off, uint32_t& end) const;
    Object orn(uint32_t off, uint32_t& end) const;
    uint32_t decode(uint32_t at, uint32_t& note, Cell& cell, uint32_t& period) const;
    void enter(uint32_t pos);
    void new_cell(Chan& c, const Cell& cell, int32_t transposition);
    void synth(Chan& c, uint32_t index);

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    uint32_t pos_off_    = 0;
    uint32_t pat_off_    = 0;
    uint32_t positions_  = 0;
    uint32_t loop_pos_   = 0;
    Object samples_[15];
    Object orns_[32];
    Object stub_; // пустой орнамент команд 0xFA и 0xFB

    uint32_t pos_   = 0;
    uint32_t line_  = 0;
    uint32_t tick_  = 0;
    uint32_t tempo_ = 0;
    uint32_t loops_ = 0;
    Rows rows_;
    Chan ch_[3];
    ChipRegs regs_;
};

} // namespace soundsinth::chiptune
