// SPDX-License-Identifier: MIT
#pragma once

// ASC Sound Master 0.x и 1.x: кадр 1/50 с -> регистры AY. Поведение - как у
// проигрывателя ZXTune (module/players/aym/ascsoundmaster.cpp). Паттерн
// хранится началами ячеек в файле.

#include <cstdint>

#include "core/chiptune/ay_tables.h"

namespace soundsinth::chiptune {

class Asc {
public:
    static constexpr uint32_t kMaxRows = 64; // разобранных строк паттерна

    // Версия по заголовку (0 или 1) и проверки ZXTune; -1 - не ASC.
    static int32_t sniff(const uint8_t* data, uint32_t size);
    // data живёт дольше объекта; зовётся один раз на свежем объекте. early -
    // поток каналов ASM до 0.12 (проигрыватели 1144 и 1189).
    bool open(const uint8_t* data, uint32_t size, bool early = false);
    // Перед модулем at - проигрыватель ASM до 0.12 ("ASM COMPILATION OF").
    static bool early_player(const uint8_t* file, uint32_t at);
    void frame(ChipRegs& out);
    uint32_t loops() const { return loops_; }
    // Версия формата в BCD (bcd_version): ASC 0.0 или 1.0.
    uint16_t version() const { return bcd_version(version_, 0); }
    // Название (author = false) или автор из идентификатора; пустая строка -
    // поля нет.
    void text(bool author, char* out, uint32_t cap) const;

private:
    struct Slider {
        int32_t sliding  = 0;
        int32_t glissade = 0;
        int32_t steps    = 0; // < 0 - без конца
        void set(int32_t s, int32_t range);
        void update();
    };
    struct Chan {
        bool enabled        = false;
        bool envelope       = false;
        bool brk            = false;
        uint32_t volume     = 15;
        int32_t vol_addon   = 0;
        uint32_t vol_delay  = 0;
        int32_t vol_step    = 0;
        uint32_t vol_count  = 0;
        int32_t base_noise  = 0;
        int32_t noise       = 0;
        uint32_t note       = 0;
        int8_t note_addon   = 0;
        uint32_t sample     = 0;
        uint32_t cur_sample = 0;
        uint32_t pos_smp    = 0;
        uint32_t orn        = 0;
        uint32_t cur_orn    = 0;
        uint32_t pos_orn    = 0;
        int32_t tone_offset = 0;
        Slider slide;
    };
    // Сэмпл (строка 3 байта) или орнамент (2 байта): строки, их число,
    // петля Loop..Limit.
    struct Object {
        const uint8_t* lines = nullptr;
        uint32_t size        = 0;
        uint32_t loop        = 0;
        uint32_t limit       = 0;
        bool looped          = false; // есть строка конца петли (бит 6)
    };
    struct Rows {
        uint32_t size  = 0;
        uint32_t count = 0;
        uint16_t line[kMaxRows];
        uint16_t cell[kMaxRows][3]; // начало ячейки, 0 - ячейки нет
        uint8_t env[kMaxRows];      // каналы, у которых за нотой идёт период огибающей
        uint8_t tempo[kMaxRows];
    };
    struct Cell;

    int32_t scan(uint32_t pattern, Rows& rows, ScanUse* use);
    uint32_t decode(uint32_t at, bool& env, Cell& cell, uint32_t& period, bool& broken) const;
    Object object(uint32_t offset, uint32_t line_bytes) const;
    // Служебная область в ranges (только на время open); учитывается и в
    // конце задействованных данных.
    bool service(ServiceRanges& ranges, uint32_t at, uint32_t bytes);
    void enter(uint32_t pos);
    void new_cell(Chan& c, const Cell& cell);
    void synth(Chan& c, uint32_t index);

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    uint32_t version_    = 1;
    bool early_          = false;
    uint32_t header_     = 0; // байт заголовка с позициями
    uint32_t pat_off_    = 0;
    uint32_t end_        = 0; // конец задействованных данных
    Object samples_[32];
    Object orns_[32];

    uint32_t pos_        = 0;
    uint32_t line_       = 0;
    uint32_t row_        = 0;
    uint32_t tick_       = 0;
    uint32_t tempo_      = 3;
    uint32_t loops_      = 0;
    uint32_t loop_tempo_ = 0; // скорость на первом входе в позицию петли
    uint32_t env_tone_   = 0;
    Rows rows_;
    Chan ch_[3];
    ChipRegs regs_;
};

} // namespace soundsinth::chiptune
