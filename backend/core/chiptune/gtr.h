// SPDX-License-Identifier: MIT
#pragma once

// Global Tracker 1.x: кадр 1/50 с -> регистры AY. Поведение - как у
// проигрывателя ZXTune (module/players/aym/globaltracker.cpp). Указатели в
// модуле - адреса Z80 от поля Address; паттерн хранится началами ячеек в
// файле.

#include <cstdint>

#include "core/chiptune/ay_tables.h"

namespace soundsinth::chiptune {

class Gtr {
public:
    static constexpr uint32_t kMaxSize = 0x2800; // дальше ZXTune не смотрит
    // Строк паттерна: 64 и пропуск до 63 строк за последней.
    static constexpr uint32_t kScanLines = 4096; // предел прохода по паттерну при открытии

    // Заголовок, позиции и области по проверкам ZXTune, без разбора паттернов.
    static bool sniff(const uint8_t* data, uint32_t size);
    // data живёт дольше объекта; зовётся один раз на свежем объекте. false -
    // не GTR или модуль битый.
    bool open(const uint8_t* data, uint32_t size);
    void frame(ChipRegs& out);
    uint32_t loops() const { return loops_; }
    void text(bool author, char* out, uint32_t cap) const;
    // Версия в BCD: 1.x, x - младшая тетрада байта 4.
    uint16_t version() const { return bcd_version(1, data_ != nullptr ? data_[4] & 0x0fu : 0u); }

private:
    struct Chan {
        bool enabled         = false;
        bool envelope        = false;
        int32_t note         = 0;
        uint32_t sample      = 0;
        uint32_t pos_smp     = 0;
        uint32_t orn         = 0;
        uint32_t pos_orn     = 0;
        uint32_t attenuation = 0; // 0..14
    };
    // Сэмпл (строка 4 байта) или орнамент (1 байт): строки, длина, петля и
    // сколько строк прочитано из файла.
    struct Object {
        const uint8_t* lines = nullptr;
        uint32_t size        = 0;
        uint32_t loop        = 0;
        uint32_t parsed      = 0;
    };
    struct Cell;

    int32_t scan(uint32_t pattern, ScanUse& use) const;
    bool pattern_end() const;
    void row();
    Object sample(uint32_t off, uint32_t& end) const;
    Object orn(uint32_t off, uint32_t& end) const;
    uint32_t decode(uint32_t at, Cell& cell, uint32_t& period) const;
    // Байт данных; аргумент за концом данных - ноль.
    uint8_t byte(uint32_t at) const { return at < size_ ? data_[at] : 0u; }
    void enter(uint32_t pos);
    void new_cell(Chan& c, const Cell& cell);
    void synth(Chan& c, uint32_t index, uint32_t& noise);

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    uint32_t addr_       = 0; // адрес загрузки: смещение в файле = адрес - addr_
    uint32_t header_     = 0;
    uint32_t positions_  = 0;
    bool v10_ = false; // версия 1.0: пауза не закрывает ячейку, орнамент не выключает огибающую
    Object samples_[15];
    Object orns_[16];

    uint32_t pos_   = 0;
    uint32_t line_  = 0;
    uint32_t tick_  = 0;
    uint32_t loops_ = 0;
    // Паттерн потоком, как у плеера Z80: ячейка канала, пропуск строк до
    // следующей и его длина; ended_ - канал A дошёл до конца.
    uint32_t at_[3]      = {};
    uint32_t counter_[3] = {};
    uint32_t period_[3]  = {};
    bool ended_          = false;
    Chan ch_[3];
    ChipRegs regs_;
};

} // namespace soundsinth::chiptune
