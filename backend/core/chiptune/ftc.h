// SPDX-License-Identifier: MIT
#pragma once

// Fast Tracker 1.x (FTC): кадр 1/50 с -> регистры AY. Поведение - как у
// проигрывателя ZXTune (module/players/aym/fasttracker.cpp). Указатели -
// адреса Z80; базовый адрес выводится из таблицы паттернов. Паттерн
// хранится началами ячеек в файле.

#include <cstdint>

#include "core/chiptune/ay_tables.h"

namespace soundsinth::chiptune {

class Ftc {
public:
    static constexpr uint32_t kMaxSize = 0x3a00; // дальше ZXTune не смотрит
    // Строк паттерна: 64 и пропуск до 31 строки за последней.
    static constexpr uint32_t kMaxRows = 64 + 32;

    // Заголовок и области по проверкам ZXTune, без разбора паттернов.
    static bool sniff(const uint8_t* data, uint32_t size);
    // data живёт дольше объекта; зовётся один раз на свежем объекте. false -
    // не FTC или модуль битый.
    bool open(const uint8_t* data, uint32_t size);
    void frame(ChipRegs& out);
    uint32_t loops() const { return loops_; }
    // Название после "Module: "; пустая строка - его нет.
    void text(bool author, char* out, uint32_t cap) const;
    // Версия в BCD: 1.xy.
    uint16_t version() const { return bcd_version(1, minor_ / 10u, minor_ % 10u); }

private:
    // Сэмпл (строка 5 байт) или орнамент (2 байта): строки, длина
    // проигрывания и петля.
    struct Object {
        const uint8_t* lines = nullptr;
        uint32_t size        = 0;
        uint32_t loop        = 0;
    };
    struct Chan {
        int32_t note          = 0;
        int32_t prev_note     = 0;
        uint32_t envelope     = 0;
        bool env_enabled      = false;
        uint32_t volume       = 15;
        int32_t volume_slide  = 0;
        int32_t noise         = 0;
        const Object* smp     = nullptr;
        uint32_t smp_pos      = 0;
        const Object* orn     = nullptr;
        uint32_t orn_pos      = 0;
        int32_t note_acc      = 0;
        int32_t tone_acc      = 0;
        int32_t noise_acc     = 0;
        int32_t smp_noise_acc = 0;
        int32_t env_acc       = 0;
        int32_t tone_addon    = 0;
        int32_t sliding       = 0;
        int32_t glissade      = 0;
        int32_t direction     = 0;
    };
    struct Rows {
        uint32_t size = 0;
        uint16_t cell[kMaxRows][3]; // начало ячейки в файле, 0 - ячейки нет
        uint8_t tempo[kMaxRows];    // 0 - не задан
    };
    struct Cell;

    int32_t scan(uint32_t pattern, Rows& rows, ScanUse* use) const;
    uint32_t decode(uint32_t at, Cell& cell, uint32_t& period) const;
    bool object(uint32_t word, uint32_t line_bytes, Object& o, uint32_t& end) const;
    void enter(uint32_t pos);
    void new_cell(Chan& c, const Cell& cell);
    void synth(Chan& c, uint32_t index);

    const uint8_t* data_    = nullptr;
    uint32_t size_          = 0;
    uint32_t base_          = 0; // адрес Z80 начала модуля
    uint32_t pat_off_       = 0;
    uint32_t positions_     = 0;
    uint32_t minor_         = 0;
    const FreqTable* table_ = nullptr;
    Object samples_[32];
    Object orns_[33];

    uint32_t pos_          = 0;
    uint32_t line_         = 0;
    uint32_t tick_         = 0;
    uint32_t tempo_        = 3;
    uint32_t loops_        = 0;
    int32_t transposition_ = 0;
    uint32_t env_type_     = 0;
    bool env_dirty_        = true;
    Rows rows_;
    Chan ch_[3];
    ChipRegs regs_;
};

} // namespace soundsinth::chiptune
