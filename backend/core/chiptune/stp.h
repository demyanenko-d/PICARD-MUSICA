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
    static constexpr uint32_t kScanLines = 4096; // предел прохода по паттерну при открытии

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
    // Позиция сэмпла, с которой канал молчит до новой ноты (плеер Z80 глушит
    // с 0x80 - строка 32; паузу ставит этим значением).
    static constexpr uint8_t kMuted = 0xfc;
    struct Chan {
        bool envelope       = false;
        int32_t attenuation = 0;
        int32_t note        = 0;
        uint32_t sample     = 0;
        uint8_t pos_smp     = kMuted; // байт строки сэмпла
        uint8_t pos_orn     = 0;
        uint32_t orn        = 0;
        int32_t slide       = 0;
        int32_t glissade    = 0;
    };
    // Сэмпл (строка 4 байта) или орнамент (1 байт): строки, байты длины и
    // петли из файла.
    struct Object {
        const uint8_t* lines = nullptr;
        uint8_t size         = 0;
        uint8_t loop         = 0;
    };
    struct Cell;

    int32_t scan(uint32_t pattern, ScanUse& use);
    bool idle(uint32_t c) const;
    void advance();
    void row();
    uint32_t decode(uint32_t at, Cell& cell, uint32_t& period, bool& broken) const;
    // Служебная область в ranges (только на время open); учитывается и в
    // конце задействованных данных.
    bool service(ServiceRanges& ranges, uint32_t at, uint32_t bytes);
    bool object(ServiceRanges& ranges, uint32_t table, uint32_t index, uint32_t line_bytes, Object& out);
    void enter(uint32_t pos);
    void new_cell(Chan& c, const Cell& cell);
    void synth(Chan& c, uint32_t index);
    // Байт данных объекта по смещению; за концом файла - 0.
    uint8_t line_byte(const Object& o, uint32_t at) const { return o.lines != nullptr && o.lines + at < data_ + size_ ? o.lines[at] : uint8_t{0}; }

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    uint32_t header_     = 10; // заголовок с идентификатором
    uint32_t delta_      = 0;  // поправка адресов Z80 к смещениям
    uint32_t end_        = 0;  // конец задействованных данных
    Object samples_[15];
    Object orns_[16];

    uint32_t pos_ = 0;
    // Паттерн потоком, как у плеера Z80: ячейка канала, пропуск строк до
    // следующей и его длина.
    uint32_t at_[3]      = {};
    uint32_t counter_[3] = {};
    uint32_t period_[3]  = {};
    uint32_t tick_       = 0;
    uint32_t loops_      = 0;
    Chan ch_[3];
    ChipRegs regs_;
};

} // namespace soundsinth::chiptune
